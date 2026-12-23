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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsets.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"

namespace hardware::virtio_gpu {

using namespace wire;

const char* VgpuCapsets::result_name(Result result) {
  switch (result) {
    case Result::Ok: return "ok";
    case Result::BadRequest: return "bad request";
    case Result::NoCapsets: return "no capsets";
    case Result::Unknown: return "no such capset or version";
    case Result::Timeout: return "timeout";
    case Result::DeviceError: return "device error";
    case Result::OutOfMemory: return "out of memory";
    case Result::NotRunning: return "not running";
  }
  return "?";
}

bool VgpuCapsets::find_info(uint32_t id, VgpuCapsetInfo* out) const {
  const uint32_t count = device_.capset_count();
  for (uint32_t i = 0; i < count; ++i) {
    VgpuCapsetInfo info;
    if (device_.capset(i, &info) && info.id == id) {
      *out = info;
      return true;
    }
  }
  return false;
}

uint32_t VgpuCapsets::max_size(uint32_t id) const {
  VgpuCapsetInfo info;
  return find_info(id, &info) ? info.max_size : 0;
}

uint32_t VgpuCapsets::cached() const {
  kernel::ScopedMutex guard(lock_);
  uint32_t n = 0;
  for (const Entry& e : entries_) n += e.data.has_value();
  return n;
}

void VgpuCapsets::device_reset(bool forget) {
  kernel::ScopedMutex guard(lock_);
  for (driver::DmaBuffer& buffer : held_) buffer.release();
  if (forget)
    for (Entry& e : entries_) e.data.reset();
}

VgpuCapsets::Result VgpuCapsets::fetch_locked(const VgpuCapsetInfo& info, uint32_t version, ByteBuffer& out) {
  VgpuControl& control = device_.control();
  VgpuCommandBuffer<GetCapset::kBytes> command(kCmdGetCapset);
  command.out().le32(info.id);
  command.out().le32(version);
  VgpuRequest request;
  request.command = command.view();
  request.expect = kRespOkCapset;
  request.timeout_us = kTimeoutUs;
  const uint64_t total = uint64_t{RespCapset::kBytes} + info.max_size;
  __atomic_fetch_add(&fetches_, 1u, __ATOMIC_RELAXED);
  if (total <= VgpuControl::kResponseBytes) {
    // The whole answer fits the slot.
    ByteBuffer raw(allocator_);
    if (!raw.put_zeros(total)) [[unlikely]] return Result::OutOfMemory;
    request.response_bytes = static_cast<uint32_t>(total);
    const VgpuResult result = control.execute(request, raw.writable_view());
    if (result.status == VgpuStatus::Timeout) [[unlikely]] return Result::Timeout;
    if (result.status == VgpuStatus::NotRunning) [[unlikely]] return Result::NotRunning;
    if (result.status != VgpuStatus::Ok) [[unlikely]] return Result::DeviceError;
    if (!out.append(raw.view().subview(RespCapset::kBytes, info.max_size))) [[unlikely]] return Result::OutOfMemory;
    return Result::Ok;
  }
  // The header in the slot, the data in a DMA buffer chained after it.
  int32_t hold = -1;
  for (uint32_t i = 0; i < kHeldBuffers && hold < 0; ++i)
    if (!held_[i].valid()) hold = static_cast<int32_t>(i);
  if (hold < 0) [[unlikely]] return Result::Timeout;   // earlier fetches the device never answered still own every buffer
  driver::DmaBuffer tail;
  if (!tail.allocate(allocator_, info.max_size, 4096, driver::DmaZone::Anywhere)) [[unlikely]] return Result::OutOfMemory;
  request.response_bytes = RespCapset::kBytes;
  request.response_tail.bus = tail.bus();
  request.response_tail.bytes = info.max_size;
  request.response_tail.device_writes = true;
  const VgpuResult result = control.execute(request);
  if (result.status == VgpuStatus::Timeout) [[unlikely]] {
    held_[hold] = static_cast<driver::DmaBuffer&&>(tail);   // the device may still write it
    return Result::Timeout;
  }
  if (result.status == VgpuStatus::NotRunning) [[unlikely]] return Result::NotRunning;
  if (result.status != VgpuStatus::Ok) [[unlikely]] return Result::DeviceError;
  tail.invalidate();   // the device wrote, the CPU reads
  if (!out.append(tail.view().first(info.max_size))) [[unlikely]] return Result::OutOfMemory;
  return Result::Ok;
}

VgpuCapsets::Result VgpuCapsets::get(uint32_t id, uint32_t version, ByteView out, uint32_t* copied) {
  *copied = 0;
  if (out.empty()) [[unlikely]] return Result::BadRequest;
  if (device_.capset_count() == 0) [[unlikely]] return Result::NoCapsets;
  VgpuCapsetInfo info;
  if (!find_info(id, &info) || version > info.max_version) [[unlikely]] return Result::Unknown;
  kernel::ScopedMutex guard(lock_);
  for (const Entry& e : entries_) {
    if (!e.data.has_value() || e.id != id || e.version != version) continue;
    const ConstByteView data = e.data.get()->view();
    const uint64_t n = data.size() < out.size() ? data.size() : out.size();
    out.first(n).copy_from(data.first(n));
    *copied = static_cast<uint32_t>(n);
    return Result::Ok;
  }
  if (!device_.running()) [[unlikely]] return Result::NotRunning;
  ByteBuffer data(allocator_);
  const Result fetched = fetch_locked(info, version, data);
  if (fetched != Result::Ok) [[unlikely]] return fetched;
  const uint64_t n = data.size() < out.size() ? data.size() : out.size();
  out.first(n).copy_from(data.view().first(n));
  *copied = static_cast<uint32_t>(n);
  // Cache it in a free entry (a full cache only means the next request asks the device again).
  for (Entry& e : entries_) {
    if (e.data.has_value()) continue;
    ByteBuffer& kept = e.data.emplace(allocator_);
    if (!kept.append(data.view())) [[unlikely]] {
      e.data.reset();
      break;
    }
    e.id = id;
    e.version = version;
    break;
  }
  return Result::Ok;
}

}  // namespace hardware::virtio_gpu
