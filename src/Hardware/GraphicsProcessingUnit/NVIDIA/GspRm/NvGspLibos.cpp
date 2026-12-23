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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLibos.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"

namespace hardware::nv_gsp {
namespace {

constexpr uint64_t kPage = 4096;
constexpr uint8_t kKindContiguous = 1;   // LibosMemoryRegionKind
constexpr uint8_t kLocSysmem = 1;        // LibosMemoryRegionLoc
constexpr const char* kLogNames[kGspLogCount] = {"LOGINIT", "LOGINTR", "LOGRM"};

void put_region(ByteView page, uint32_t index, StringView name, uint64_t address, uint64_t bytes) {
  namespace A = r535::LibosMemoryRegionInitArgument;
  const ByteView entry = page.subview(uint64_t{index} * A::kBytes, A::kBytes);
  put64(entry, A::kId8, nv_gsp_libos_id8(name));
  put64(entry, A::kPa, address);
  put64(entry, A::kSize, bytes);
  put8(entry, A::kKind, kKindContiguous);
  put8(entry, A::kLoc, kLocSysmem);
}

}  // namespace

uint64_t nv_gsp_libos_id8(StringView name) {
  uint64_t value = 0;
  for (const char c : name.chars()) value = (value << 8) | static_cast<uint8_t>(c);
  return value;
}

bool NvGspLibos::allocate() {
  release();
  bool ok = arguments_.allocate(allocator_, kPage, kPage) && rm_arguments_.allocate(allocator_, kGspRmArgumentsBytes, kPage);
  for (driver::DmaBuffer& buffer : logs_) ok = ok && buffer.allocate(allocator_, kGspLogBytes, kPage);
  if (!ok) [[unlikely]] {
    release();
    return false;
  }
  // Each log: put = 0, then the bus address of each of its pages (libos maps the buffer with them).
  for (driver::DmaBuffer& buffer : logs_) {
    const ByteView words = buffer.view();
    for (uint64_t page = 0; page < kGspLogBytes / kPage; ++page) put64(words, 8 + page * 8, buffer.bus() + page * kPage);
    buffer.clean();
  }
  const ByteView page = arguments_.view();
  for (uint32_t i = 0; i < kGspLogCount; ++i) put_region(page, i, kLogNames[i], logs_[i].bus(), kGspLogBytes);
  put_region(page, kGspLogCount, "RMARGS", rm_arguments_.bus(), kGspRmArgumentsBytes);
  // Entry 4 stays zero: the terminator.
  arguments_.clean();
  return true;
}

void NvGspLibos::release() {
  arguments_.release();
  rm_arguments_.release();
  for (driver::DmaBuffer& buffer : logs_) buffer.release();
}

ConstByteView NvGspLibos::log(NvGspLog which) const {
  const driver::DmaBuffer& buffer = logs_[static_cast<uint32_t>(which)];
  buffer.invalidate();
  return buffer.view();
}

void NvGspLibos::write_rm_arguments(NvGspVersion version, const NvGspQueueGeometry& queues, bool resume) {
  const ByteView args = rm_arguments_.view();
  args.fill(0);
  const bool v535 = version == NvGspVersion::R535;
  namespace Q = r535::MESSAGE_QUEUE_INIT_ARGUMENTS;   // the four fields both versions share sit at the same offsets
  static_assert(Q::kCmdQueueOffset == r570::MESSAGE_QUEUE_INIT_ARGUMENTS::kCmdQueueOffset && Q::kStatQueueOffset == r570::MESSAGE_QUEUE_INIT_ARGUMENTS::kStatQueueOffset);
  put64(args, Q::kSharedMemPhysAddr, queues.shared_address);
  put32(args, Q::kPageTableEntryCount, queues.page_count);
  put64(args, Q::kCmdQueueOffset, queues.command_offset);
  put64(args, Q::kStatQueueOffset, queues.status_offset);
  // (535: the lockless queue offsets stay 0.)
  namespace S = r535::GSP_SR_INIT_ARGUMENTS;
  const uint64_t sr = v535 ? r535::GSP_ARGUMENTS_CACHED::kSrInitArguments : r570::GSP_ARGUMENTS_CACHED::kSrInitArguments;
  if (resume) {
    put32(args, sr + S::kOldLevel, 3);
    put32(args, sr + S::kFlags, v535 ? 0u : 0x5u);   // 570.144: bit 0 preserving, bit 2 PM transition
    put8(args, sr + S::kBInPMTransition, 1);
  }
  // gpuInstance 0, profiler arguments 0; 570.144 adds bDmemStack = 1.
  if (!v535) put8(args, r570::GSP_ARGUMENTS_CACHED::kBDmemStack, 1);
  rm_arguments_.clean();
}

uint64_t NvGspLogReader::put(ConstByteView log) {
  if (log.size() < 16) return 0;
  return get64(log, 0);
}

bool NvGspLogReader::read_new(ConstByteView log, ByteBuffer& out, bool* overwritten) {
  *overwritten = false;
  if (log.size() < 16) [[unlikely]] return true;
  const uint64_t ring = log.size() / 8 - 1;
  const uint64_t now = put(log);
  if (now < last_put_) last_put_ = 0;   // the log started over
  uint64_t from = last_put_;
  if (now - from > ring) {
    *overwritten = true;
    from = now - ring;
  }
  if (!out.reserve_more((now - from) * 8)) [[unlikely]] return false;
  for (uint64_t k = from; k < now; ++k) {
    const uint64_t word = get64(log, 8 * (1 + k % ring));
    uint8_t bytes[8];
    for (uint32_t i = 0; i < 8; ++i) bytes[i] = static_cast<uint8_t>(word >> (8 * i));
    (void)out.append(ConstByteView(bytes, 8));
  }
  last_put_ = now;
  return true;
}

}  // namespace hardware::nv_gsp
