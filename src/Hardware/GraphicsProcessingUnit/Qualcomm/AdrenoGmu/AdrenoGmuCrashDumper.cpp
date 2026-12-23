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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCrashDumper.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {
namespace {

void put64(ByteView bytes, uint64_t value) {
  for (uint32_t i = 0; i < 8; ++i) bytes[i] = static_cast<uint8_t>(value >> (8 * i));
}

uint32_t get32(ConstByteView bytes) {
  return uint32_t{bytes[0]} | uint32_t{bytes[1]} << 8 | uint32_t{bytes[2]} << 16 | uint32_t{bytes[3]} << 24;
}

}  // namespace

AdrenoGmuCrashDumper::Status AdrenoGmuCrashDumper::allocate(IAdrenoGmuGpuMemory& memory) {
  if (allocated()) return Status::Ok;
  GpuBuffer buffer;
  if (!memory.allocate_writable(kBufferBytes, false, &buffer)) [[unlikely]] return Status::NoMemory;
  if (buffer.host.size() < kBufferBytes || buffer.gpu_address == 0 || (buffer.gpu_address & 0xf) != 0 ||
      buffer.gpu_address > UINT64_MAX - kBufferBytes) [[unlikely]] {
    memory.release(buffer);
    return Status::NoMemory;
  }
  buffer_ = buffer;
  buffer_.host = buffer.host.first(kBufferBytes);
  begin_script();
  return Status::Ok;
}

void AdrenoGmuCrashDumper::release(IAdrenoGmuGpuMemory& memory) {
  if (!allocated()) return;
  memory.release(buffer_);
  buffer_ = GpuBuffer{};
  entries_ = data_used_ = 0;
  ended_ = valid_ = false;
}

void AdrenoGmuCrashDumper::begin_script() {
  entries_ = data_used_ = 0;
  ended_ = valid_ = false;
  if (allocated()) buffer_.host.first(kScriptBytes).fill(0);
}

AdrenoGmuCrashDumper::Status AdrenoGmuCrashDumper::put(uint64_t word0, uint64_t word1) {
  // One entry stays free for the end entry.
  if (entries_ + 1 >= kMaxEntries) [[unlikely]] return Status::ScriptFull;
  const ByteView entry = buffer_.host.subview(uint64_t{entries_} * kEntryBytes, kEntryBytes);
  put64(entry.first(8), word0);
  put64(entry.subview(8, 8), word1);
  ++entries_;
  return Status::Ok;
}

AdrenoGmuCrashDumper::Status AdrenoGmuCrashDumper::add_write(uint32_t reg, uint32_t value) {
  if (!allocated()) [[unlikely]] return Status::NotAllocated;
  if (ended_) [[unlikely]] return Status::NotEnded;
  if (reg > kMaxRegister) [[unlikely]] return Status::BadRegister;
  return put(value, uint64_t{reg} << 44 | kWriteFlag | 1);
}

AdrenoGmuCrashDumper::Status AdrenoGmuCrashDumper::add_read(uint32_t reg, uint32_t dwords, uint32_t* data_offset) {
  if (!allocated()) [[unlikely]] return Status::NotAllocated;
  if (ended_) [[unlikely]] return Status::NotEnded;
  if (reg > kMaxRegister) [[unlikely]] return Status::BadRegister;
  if (dwords == 0 || dwords > kMaxCount) [[unlikely]] return Status::BadCount;
  // The registers read must also stay inside the 20-bit register numbering.
  if (dwords - 1 > kMaxRegister - reg) [[unlikely]] return Status::BadRegister;
  const uint64_t bytes = uint64_t{dwords} * 4;
  if (bytes > kDataBytes - data_used_) [[unlikely]] return Status::DataFull;
  const uint32_t offset = data_used_;
  const Status status = put(buffer_.gpu_address + kScriptBytes + offset, uint64_t{reg} << 44 | dwords);
  if (status != Status::Ok) [[unlikely]] return status;
  data_used_ += static_cast<uint32_t>(bytes);
  *data_offset = offset;
  return Status::Ok;
}

AdrenoGmuCrashDumper::Status AdrenoGmuCrashDumper::end_script() {
  if (!allocated()) [[unlikely]] return Status::NotAllocated;
  if (ended_) [[unlikely]] return Status::NotEnded;
  const ByteView entry = buffer_.host.subview(uint64_t{entries_} * kEntryBytes, kEntryBytes);
  entry.fill(0);
  ++entries_;
  ended_ = true;
  valid_ = false;
  driver::dma_clean(buffer_.host.first(uint64_t{entries_} * kEntryBytes));
  return Status::Ok;
}

AdrenoGmuCrashDumper::Status AdrenoGmuCrashDumper::run(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power,
                                                       driver::ITimeSource& time, const RunInput& input) {
  valid_ = false;
  if (!allocated()) [[unlikely]] return Status::NotAllocated;
  if (!ended_) [[unlikely]] return Status::NotEnded;
  if (!input.gpu_initialized) [[unlikely]] return Status::NotInitialized;
  const Generation gen = generation(chip);
  if (input.smmu_stalled) [[unlikely]] return Status::SmmuStalled;
  if (gen != Generation::A8xx && (map.gpu_read(reg::gpu::kRbbmStatus3) & reg::gpu::kRbbmStatus3_SmmuStalledOnFault.mask())) [[unlikely]] {
    return Status::SmmuStalled;
  }
  // Step 2: SPTPRAC must be on. Its status register exists in the A6xx numbering (wrapper and RGMU chips included); A7xx and A8xx report the GX
  // power state in their own registers instead.
  const bool powered = gen == Generation::A6xx ? sptprac_is_on(map) : gx_is_on(map, chip, power);
  if (!powered) [[unlikely]] return Status::PowerOff;
  const AdrenoGmuRegisterSet& set = map.set();
  if (input.after_hang) map.gpu_write(set.cp_sqe_cntl, 3);
  // The script and the cleared data area reach memory before the CP is told about them.
  driver::dma_clean(buffer_.host.first(uint64_t{entries_} * kEntryBytes));
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  map.gpu_write64(set.cp_crash_dump_script_base, buffer_.gpu_address);
  map.gpu_write(set.cp_crash_dump_cntl, 1);
  uint32_t last = 0;
  const bool done = map.gpu_poll(set.cp_crash_dump_status, kStatusDone, kStatusDone, time, kTimeoutUs, kPollUs, &last);
  last_status_ = last;
  map.gpu_write(set.cp_crash_dump_cntl, 0);
  if (!done) [[unlikely]] return Status::Timeout;
  if (data_used_ != 0) driver::dma_invalidate(buffer_.host.subview(kScriptBytes, data_used_));
  valid_ = true;
  return Status::Ok;
}

bool AdrenoGmuCrashDumper::data(uint32_t data_offset, ArrayView<uint32_t> out) const {
  if (!valid_ || (data_offset & 3) != 0) [[unlikely]] return false;
  const uint64_t bytes = uint64_t{out.size()} * 4;
  if (data_offset > data_used_ || bytes > data_used_ - data_offset) [[unlikely]] return false;
  const ConstByteView area = ConstByteView(buffer_.host).subview(kScriptBytes + data_offset, bytes);
  for (uint32_t i = 0; i < out.size(); ++i) out[i] = get32(area.subview(uint64_t{i} * 4, 4));
  return true;
}

}  // namespace hardware::adreno_gmu
