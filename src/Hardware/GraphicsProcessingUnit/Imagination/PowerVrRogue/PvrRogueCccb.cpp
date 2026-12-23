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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCccb.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwProtocol.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::pvr_rogue {
namespace {

using Ctl = fwif::RogueFwifCccbCtl;
using Header = fwif::RogueFwifCcbCmdHeader;
static_assert(Header::kSize == kCccbHeaderBytes);
// The largest payload a job may carry: one command filling half the ring less the margin.
constexpr uint64_t kMaxJobBytes = kCccbBytes / 2 - kCccbHeaderBytes;

}  // namespace

GpuStatus PvrRogueCccb::create(PvrRogueFirmwareHeap& heap) {
  destroy();
  FwMemoryError error = heap.allocate(Ctl::kSize, false, ctl_);
  if (error == FwMemoryError::None) error = heap.allocate(kCccbBytes, false, ring_);
  if (error != FwMemoryError::None) [[unlikely]] {
    destroy();
    return error == FwMemoryError::NotReady ? GpuStatus::Invalid : GpuStatus::NoMemory;
  }
  reset();
  return GpuStatus::Ok;
}

void PvrRogueCccb::destroy() {
  ring_.release();
  ctl_.release();
  write_ = 0;
}

void PvrRogueCccb::reset() {
  if (!ctl_.valid()) return;
  ctl_.zero();
  ring_.zero();
  ctl_.write(Ctl::write_offset, 0);
  ctl_.write(Ctl::read_offset, 0);
  ctl_.write(Ctl::wrap_mask, kCccbBytes - 1);
  write_ = 0;
}

uint32_t PvrRogueCccb::read_offset() const { return ctl_.valid() ? static_cast<uint32_t>(ctl_.read(Ctl::read_offset)) : 0; }

uint64_t PvrRogueCccb::job_bytes_at(uint32_t start, ArrayView<const CccbCommand> commands, uint32_t* end) {
  uint64_t total = 0;
  for (const CccbCommand& command : commands) {
    if (command.payload.size() > kMaxJobBytes) [[unlikely]] return 0;
    total += cccb_command_bytes(command.payload.size());
  }
  if (total == 0 || total > kMaxJobBytes) [[unlikely]] return 0;   // job + 40 <= ring / 2
  // Where padding falls, from the current write offset.
  uint64_t consumed = 0;
  uint32_t at = start & (kCccbBytes - 1);
  for (const CccbCommand& command : commands) {
    const uint32_t bytes = static_cast<uint32_t>(cccb_command_bytes(command.payload.size()));
    const uint32_t remaining = kCccbBytes - at;
    if (remaining < bytes + kCccbHeaderBytes) {
      consumed += remaining;
      at = 0;
    }
    consumed += bytes;
    at = (at + bytes) & (kCccbBytes - 1);
  }
  if (end) *end = at;
  return consumed;
}

void PvrRogueCccb::write_command(uint32_t type, uint32_t ext_ref, uint32_t int_ref, ConstByteView payload, uint32_t payload_bytes) {
  uint8_t header[kCccbHeaderBytes] = {};
  ByteWriter writer{ByteView(header)};
  writer.le32(type);
  writer.le32(payload_bytes);
  writer.le32(ext_ref);
  writer.le32(int_ref);   // the workload-estimation kick data stays zero
  const ByteView ring = ring_.view();
  ring.subview(write_, kCccbHeaderBytes).copy_from(ConstByteView(header));
  const ByteView body = ring.subview(write_ + kCccbHeaderBytes, payload_bytes);
  body.fill(0);
  if (!payload.empty()) body.first(payload.size()).copy_from(payload);
  driver::dma_clean(ring.subview(write_, kCccbHeaderBytes + payload_bytes));
  write_ = (write_ + kCccbHeaderBytes + payload_bytes) & (kCccbBytes - 1);
}

GpuStatus PvrRogueCccb::write_job(ArrayView<const CccbCommand> commands) {
  if (!ready()) [[unlikely]] return GpuStatus::Invalid;
  const uint64_t needed = job_bytes(commands);
  if (needed == 0) [[unlikely]] return GpuStatus::Invalid;
  if (needed > free_bytes()) return GpuStatus::NoSpace;   // the firmware has not read far enough yet: an ordinary outcome
  for (const CccbCommand& command : commands) {
    const uint32_t payload_bytes = static_cast<uint32_t>(((command.payload.size() + 7) & ~uint64_t{7}));
    const uint32_t remaining = kCccbBytes - write_;
    if (remaining < kCccbHeaderBytes + payload_bytes + kCccbHeaderBytes) write_command(cccb::kPadding, 0, 0, ConstByteView(), remaining - kCccbHeaderBytes);
    write_command(command.type, command.ext_job_ref, command.int_job_ref, command.payload, payload_bytes);
  }
  return GpuStatus::Ok;
}

}  // namespace hardware::pvr_rogue
