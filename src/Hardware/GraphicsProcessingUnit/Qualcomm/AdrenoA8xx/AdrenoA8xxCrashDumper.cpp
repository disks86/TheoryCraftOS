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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCrashDumper.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

namespace hardware::adreno_a8xx {
namespace {

void put32(ByteView bytes, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) bytes[i] = static_cast<uint8_t>(value >> (8 * i));
}
void put64(ByteView bytes, uint64_t value) {
  put32(bytes.first(4), static_cast<uint32_t>(value));
  put32(bytes.subview(4, 4), static_cast<uint32_t>(value >> 32));
}
uint32_t get32(ConstByteView bytes) {
  return uint32_t{bytes[0]} | uint32_t{bytes[1]} << 8 | uint32_t{bytes[2]} << 16 | uint32_t{bytes[3]} << 24;
}

}  // namespace

const char* AdrenoA8xxCrashDumper::status_name(Status status) {
  switch (status) {
    case Status::Ok: return "ok";
    case Status::NoMemory: return "no memory";
    case Status::NotAllocated: return "not allocated";
    case Status::BadRegister: return "register out of range";
    case Status::BadCount: return "bad dword count";
    case Status::ScriptFull: return "script full";
    case Status::DataFull: return "data area full";
    case Status::NotUsable: return "timed out earlier in this capture";
    case Status::Timeout: return "the sentinel did not change";
    case Status::Incomplete: return "the script did not finish";
  }
  return "?";
}

AdrenoA8xxCrashDumper::Status AdrenoA8xxCrashDumper::allocate(AdrenoA8xxGpuMemory& memory) {
  if (allocated()) return Status::Ok;
  adreno_gmu::GpuBuffer buffer;
  if (memory.allocate(kBufferBytes, 0, &buffer) != GpuMemoryStatus::Ok) [[unlikely]] return Status::NoMemory;
  if (buffer.host.size() < kBufferBytes || (buffer.gpu_address & 0xf) != 0) [[unlikely]] {
    (void)memory.free(buffer);
    return Status::NoMemory;
  }
  buffer_ = buffer;
  buffer_.host = buffer.host.first(kBufferBytes);
  begin_script();
  return Status::Ok;
}

void AdrenoA8xxCrashDumper::release(AdrenoA8xxGpuMemory& memory) {
  if (!allocated()) return;
  (void)memory.free(buffer_);
  buffer_ = adreno_gmu::GpuBuffer{};
  entries_ = data_dwords_ = 0;
  usable_ = valid_ = false;
}

void AdrenoA8xxCrashDumper::begin_script() {
  entries_ = data_dwords_ = 0;
  valid_ = false;
}

AdrenoA8xxCrashDumper::Status AdrenoA8xxCrashDumper::put(uint64_t word0, uint64_t word1) {
  // Two entries stay free for the end entry and its zero entry.
  if (entries_ >= kMaxEntries - 2) [[unlikely]] return Status::ScriptFull;
  const ByteView entry = buffer_.host.subview(uint64_t{entries_} * kEntryBytes, kEntryBytes);
  put64(entry.first(8), word0);
  put64(entry.subview(8, 8), word1);
  ++entries_;
  return Status::Ok;
}

AdrenoA8xxCrashDumper::Status AdrenoA8xxCrashDumper::add_write(uint32_t reg, uint32_t value) {
  if (!allocated()) [[unlikely]] return Status::NotAllocated;
  if (reg > kMaxRegister) [[unlikely]] return Status::BadRegister;
  return put(value, uint64_t{reg} << 44 | kWriteFlag | 1);
}

AdrenoA8xxCrashDumper::Status AdrenoA8xxCrashDumper::add_read(uint32_t reg, uint32_t dwords, uint32_t* data_index) {
  if (!allocated()) [[unlikely]] return Status::NotAllocated;
  if (reg > kMaxRegister || (dwords != 0 && dwords - 1 > kMaxRegister - reg)) [[unlikely]] return Status::BadRegister;
  if (dwords == 0 || dwords > kMaxCount) [[unlikely]] return Status::BadCount;
  if (dwords > kDataDwords - data_dwords_) [[unlikely]] return Status::DataFull;
  const uint64_t address = buffer_.gpu_address + kDataOffset + uint64_t{data_dwords_} * 4;
  const Status status = put(address, uint64_t{reg} << 44 | dwords);
  if (status != Status::Ok) [[unlikely]] return status;
  *data_index = data_dwords_;
  data_dwords_ += dwords;
  return Status::Ok;
}

uint32_t AdrenoA8xxCrashDumper::sentinel() const {
  const ConstByteView word = buffer_.host.subview(kSentinelOffset, 4);
  AdrenoA8xxGpuMemory::invalidate(word);
  return get32(word);
}

AdrenoA8xxCrashDumper::Status AdrenoA8xxCrashDumper::run(driver::IRegisterSpace& gpu, driver::ITimeSource& time) {
  valid_ = false;
  if (!allocated()) [[unlikely]] return Status::NotAllocated;
  if (!usable_) [[unlikely]] return Status::NotUsable;
  // Step 1's end: the end entry reads CP_CRASH_DUMP_STATUS into the sentinel, then the zero entry. (put() kept two entries free.)
  const ByteView end = buffer_.host.subview(uint64_t{entries_} * kEntryBytes, 2 * kEntryBytes);
  put64(end.first(8), sentinel_address());
  put64(end.subview(8, 8), uint64_t{reg::gpu::kCpCrashDumpStatus} << 44 | 1);
  end.subview(16, 16).fill(0);
  // Step 2: the sentinel preset. Script and sentinel reach memory before the CP is told about them.
  put32(buffer_.host.subview(kSentinelOffset, 4), kSentinelPreset);
  AdrenoA8xxGpuMemory::clean(buffer_.host.first(kSentinelOffset + 4));
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  ++runs_;
  // Step 3.
  gpu.write32(uint64_t{reg::gpu::kCpCrashDumpScriptBase} * 4, static_cast<uint32_t>(buffer_.gpu_address));
  gpu.write32(uint64_t{reg::gpu::kCpCrashDumpScriptBase + 1} * 4, static_cast<uint32_t>(buffer_.gpu_address >> 32));
  gpu.write32(uint64_t{reg::gpu::kCpCrashDumpCntl} * 4, 1);
  // Step 4: the sentinel changes when the end entry ran.
  const uint64_t start = time.now_us();
  bool changed = sentinel() != kSentinelPreset;
  while (!changed && time.now_us() - start < kTimeoutUs) {
    time.delay_us(kPollUs);
    changed = sentinel() != kSentinelPreset;
  }
  // Step 5: the status, then the control register back to 0 (which clears the status).
  last_status_ = gpu.read32(uint64_t{reg::gpu::kCpCrashDumpStatus} * 4);
  gpu.write32(uint64_t{reg::gpu::kCpCrashDumpCntl} * 4, 0);
  if (!changed) [[unlikely]] {
    usable_ = false;
    return Status::Timeout;
  }
  if ((last_status_ & kStatusDone) == 0) [[unlikely]] {
    usable_ = false;
    return Status::Incomplete;
  }
  if (data_dwords_ != 0) AdrenoA8xxGpuMemory::invalidate(buffer_.host.subview(kDataOffset, uint64_t{data_dwords_} * 4));
  valid_ = true;
  return Status::Ok;
}

bool AdrenoA8xxCrashDumper::data(uint32_t index, uint32_t* out) const {
  if (!valid_ || index >= data_dwords_) [[unlikely]] return false;
  *out = get32(buffer_.host.subview(kDataOffset + uint64_t{index} * 4, 4));
  return true;
}

}  // namespace hardware::adreno_a8xx
