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

#include "AgxUapi.hpp"
#include "AgxInitData.hpp"
#include "AgxVm.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::agx {

namespace {

bool page_aligned(uint64_t value) { return (value & (uapi::kPageBytes - 1)) == 0; }

// The writer of an out field: the block must have the ioctl's size, the field lies inside it (little-endian, as every asahi structure).
[[nodiscard]] Status patch(ByteView block, uint32_t expected, uint64_t offset, uint64_t value, uint32_t bytes) {
  if (block.size() != expected) [[unlikely]] return Status::Invalid;
  uint8_t encoded[8];
  for (uint32_t i = 0; i < 8; ++i) encoded[i] = static_cast<uint8_t>(value >> (8 * i));
  ByteView field;
  if (!block.try_subview(offset, bytes, &field) || !field.copy_from(ConstByteView(encoded, bytes))) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}
[[nodiscard]] Status patch32(ByteView block, uint32_t expected, uint64_t offset, uint32_t value) { return patch(block, expected, offset, value, 4); }
[[nodiscard]] Status patch64(ByteView block, uint32_t expected, uint64_t offset, uint64_t value) { return patch(block, expected, offset, value, 8); }

}  // namespace

Status agx_decode_get_params(ConstByteView block, AgxGetParamsArgs* out) {
  *out = AgxGetParamsArgs();
  if (block.size() != uapi::kGetParamsBytes) [[unlikely]] return Status::Invalid;
  ByteReader r(block);
  out->param_group = r.le32();
  const uint32_t pad = r.le32();
  out->pointer = r.le64();
  out->size = r.le64();
  if (!r.ok() || out->param_group != 0 || pad != 0) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_decode_get_time(ConstByteView block, AgxGetTimeArgs* out) {
  *out = AgxGetTimeArgs();
  if (block.size() != uapi::kGetTimeBytes) [[unlikely]] return Status::Invalid;
  ByteReader r(block);
  out->flags = r.le64();
  if (!r.ok() || out->flags != 0) [[unlikely]] return Status::Invalid;
  return Status::Ok;   // gpu_timestamp is out only: whatever the caller left there is ignored
}

Status agx_decode_vm_create(ConstByteView block, AgxVmCreateArgs* out) {
  *out = AgxVmCreateArgs();
  if (block.size() != uapi::kVmCreateBytes) [[unlikely]] return Status::Invalid;
  ByteReader r(block);
  out->kernel_start = r.le64();
  out->kernel_end = r.le64();
  (void)r.le32();   // vm_id: out
  const uint32_t pad = r.le32();
  if (!r.ok() || pad != 0) [[unlikely]] return Status::Invalid;
  const uint64_t start = out->kernel_start, end = out->kernel_end;
  if (!page_aligned(start) || !page_aligned(end)) [[unlikely]] return Status::Invalid;
  if (start < vm::kWindowStart || end > vm::kWindowEnd || end <= start || end - start < vm::kKernelMinBytes) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_decode_id(ConstByteView block, AgxIdArgs* out) {
  *out = AgxIdArgs();
  if (block.size() != 8) [[unlikely]] return Status::Invalid;
  ByteReader r(block);
  out->id = r.le32();
  const uint32_t pad = r.le32();
  if (!r.ok() || pad != 0) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_decode_vm_bind(ConstByteView block, AgxVmBindArgs* out) {
  *out = AgxVmBindArgs();
  if (block.size() != uapi::kVmBindBytes) [[unlikely]] return Status::Invalid;
  ByteReader r(block);
  out->vm_id = r.le32();
  out->num_binds = r.le32();
  out->stride = r.le32();
  const uint32_t pad = r.le32();
  out->userptr = r.le64();
  if (!r.ok() || pad != 0 || out->stride == 0) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_decode_bind_op(ConstByteView element, AgxBindOp* out) {
  *out = AgxBindOp();
  uint8_t known[uapi::kBindOpBytes] = {};
  const uint64_t take = element.size() < uapi::kBindOpBytes ? element.size() : uapi::kBindOpBytes;
  if (!ByteView(known, sizeof(known)).first(take).copy_from(element.first(take))) [[unlikely]] return Status::Invalid;
  for (uint64_t i = take; i < element.size(); ++i) {
    if (element[i] != 0) [[unlikely]] return Status::Invalid;   // a newer field this unit would ignore
  }
  ByteReader r(ConstByteView(known, sizeof(known)));
  out->flags = r.le32();
  out->handle = r.le32();
  out->offset = r.le64();
  out->range = r.le64();
  out->addr = r.le64();
  if (!r.ok() || (out->flags & ~vm::kBindKnown) != 0) [[unlikely]] return Status::Invalid;
  if (!page_aligned(out->range) || !page_aligned(out->addr) || out->range == 0 || out->addr > UINT64_MAX - out->range) [[unlikely]] {
    return Status::Invalid;
  }
  if ((out->flags & vm::kBindUnbind) != 0) {
    out->handle = 0;   // handle and offset are ignored for an unbind (17.3)
    out->offset = 0;
    return Status::Ok;
  }
  if (!page_aligned(out->offset) || out->offset > UINT64_MAX - out->range) [[unlikely]] return Status::Invalid;
  if ((out->flags & (vm::kBindRead | vm::kBindWrite)) == 0) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_decode_gem_create(ConstByteView block, AgxGemCreateArgs* out) {
  *out = AgxGemCreateArgs();
  if (block.size() != uapi::kGemCreateBytes) [[unlikely]] return Status::Invalid;
  ByteReader r(block);
  out->size = r.le64();
  out->flags = r.le32();
  out->vm_id = r.le32();
  (void)r.le32();   // handle: out
  const uint32_t pad = r.le32();
  if (!r.ok() || pad != 0 || (out->flags & ~uapi::kGemKnown) != 0) [[unlikely]] return Status::Invalid;
  if (out->vm_id != 0 && (out->flags & uapi::kGemVmPrivate) == 0) [[unlikely]] return Status::Invalid;
  if (out->size == 0 || out->size > UINT64_MAX - (uapi::kPageBytes - 1)) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_decode_gem_mmap_offset(ConstByteView block, AgxGemMmapOffsetArgs* out) {
  *out = AgxGemMmapOffsetArgs();
  if (block.size() != uapi::kGemMmapOffsetBytes) [[unlikely]] return Status::Invalid;
  ByteReader r(block);
  out->handle = r.le32();
  out->flags = r.le32();
  if (!r.ok() || out->flags != 0) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_decode_gem_bind_object(ConstByteView block, AgxGemBindObjectArgs* out) {
  *out = AgxGemBindObjectArgs();
  if (block.size() != uapi::kGemBindObjectBytes) [[unlikely]] return Status::Invalid;
  ByteReader r(block);
  out->op = r.le32();
  out->flags = r.le32();
  out->handle = r.le32();
  out->vm_id = r.le32();
  out->offset = r.le64();
  out->range = r.le64();
  out->object_handle = r.le32();
  const uint32_t pad = r.le32();
  if (!r.ok() || pad != 0 || out->vm_id != 0 || out->flags != uapi::kBindObjectTimestamps) [[unlikely]] return Status::Invalid;
  if (out->op != uapi::kBindObjectBind && out->op != uapi::kBindObjectUnbind) [[unlikely]] return Status::Invalid;
  if (out->op == uapi::kBindObjectBind) {
    if (!page_aligned(out->offset) || !page_aligned(out->range) || out->range == 0 || out->offset > UINT64_MAX - out->range) [[unlikely]] {
      return Status::Invalid;
    }
    out->object_handle = 0;   // out for a bind
  }
  return Status::Ok;
}

Status agx_decode_queue_create(ConstByteView block, AgxQueueCreateArgs* out) {
  *out = AgxQueueCreateArgs();
  if (block.size() != uapi::kQueueCreateBytes) [[unlikely]] return Status::Invalid;
  ByteReader r(block);
  out->flags = r.le32();
  out->vm_id = r.le32();
  out->priority = r.le32();
  (void)r.le32();   // queue_id: out
  out->usc_exec_base = r.le64();
  if (!r.ok() || out->flags != 0 || out->priority > uapi::kPriorityMedium) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_decode_submit(ConstByteView block, AgxSubmitArgs* out) {
  *out = AgxSubmitArgs();
  if (block.size() != uapi::kSubmitBytes) [[unlikely]] return Status::Invalid;
  ByteReader r(block);
  out->syncs = r.le64();
  out->cmdbuf = r.le64();
  out->flags = r.le32();
  out->queue_id = r.le32();
  out->in_sync_count = r.le32();
  out->out_sync_count = r.le32();
  out->cmdbuf_size = r.le32();
  const uint32_t pad = r.le32();
  if (!r.ok() || pad != 0 || out->flags != 0) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_decode_sync(ConstByteView element, AgxSync* out) {
  *out = AgxSync();
  if (element.size() != uapi::kSyncBytes) [[unlikely]] return Status::Invalid;
  ByteReader r(element);
  out->sync_type = r.le32();
  out->handle = r.le32();
  out->timeline_value = r.le64();
  if (!r.ok() || out->sync_type > uapi::kSyncTimeline) [[unlikely]] return Status::Invalid;
  if (out->sync_type == uapi::kSyncBinary && out->timeline_value != 0) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status agx_encode_get_time(const AgxGetTimeArgs& args, ByteView block) { return patch64(block, uapi::kGetTimeBytes, 8, args.gpu_timestamp); }
Status agx_encode_vm_create(const AgxVmCreateArgs& args, ByteView block) { return patch32(block, uapi::kVmCreateBytes, 16, args.vm_id); }
Status agx_encode_gem_create(const AgxGemCreateArgs& args, ByteView block) { return patch32(block, uapi::kGemCreateBytes, 16, args.handle); }
Status agx_encode_gem_mmap_offset(const AgxGemMmapOffsetArgs& args, ByteView block) { return patch64(block, uapi::kGemMmapOffsetBytes, 8, args.offset); }
Status agx_encode_gem_bind_object(const AgxGemBindObjectArgs& args, ByteView block) {
  return patch32(block, uapi::kGemBindObjectBytes, 32, args.object_handle);
}
Status agx_encode_queue_create(const AgxQueueCreateArgs& args, ByteView block) { return patch32(block, uapi::kQueueCreateBytes, 12, args.queue_id); }

AgxParamsGlobal agx_params_global(const GpuIdentity& identity, uint32_t chip_id, uint64_t max_frequency_hz, uint32_t fault_control) {
  AgxParamsGlobal p;
  p.features = fault_control == kDefaultFaultControl ? uapi::kFeatureSoftFaults : 0;
  p.gpu_generation = identity.generation;
  p.gpu_variant = static_cast<uint8_t>(identity.variant);
  p.gpu_revision = identity.revision_code;
  p.chip_id = chip_id;
  p.num_dies = identity.dies;
  p.num_clusters_total = identity.clusters;
  p.num_cores_per_cluster = identity.cores_per_cluster;
  p.max_frequency_khz = static_cast<uint32_t>(max_frequency_hz / 1000);
  const uint32_t clusters = identity.clusters < uapi::kMaxClusters ? identity.clusters : uapi::kMaxClusters;
  for (uint32_t i = 0; i < clusters; ++i) p.core_masks[i] = identity.core_masks[i];
  p.vm_start = vm::kWindowStart;
  p.vm_end = vm::kWindowEnd;
  p.vm_kernel_min_size = vm::kKernelMinBytes;
  p.max_commands_per_submission = uapi::kMaxCommandsPerSubmission;
  p.max_attachments = uapi::kMaxAttachments;
  p.command_timestamp_frequency_hz = uapi::kCommandTimestampFrequencyHz;
  return p;
}

void agx_encode_params_global(const AgxParamsGlobal& p, ByteView out) {
  ByteWriter w(out);
  w.le64(p.features);
  w.le32(p.gpu_generation);
  w.le32(p.gpu_variant);
  w.le32(p.gpu_revision);
  w.le32(p.chip_id);
  w.le32(p.num_dies);
  w.le32(p.num_clusters_total);
  w.le32(p.num_cores_per_cluster);
  w.le32(p.max_frequency_khz);
  for (uint64_t mask : p.core_masks) w.le64(mask);
  w.le64(p.vm_start);
  w.le64(p.vm_end);
  w.le64(p.vm_kernel_min_size);
  w.le32(p.max_commands_per_submission);
  w.le32(p.max_attachments);
  w.le64(p.command_timestamp_frequency_hz);
}

}  // namespace hardware::agx
