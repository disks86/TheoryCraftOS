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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuNativeRequests.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::virtio_gpu {

using namespace wire::native;

namespace {
constexpr uint32_t kAlign4 = 4, kAlign8 = 8;   // host check 2: amdgpu 8, the others 4
}  // namespace

bool vgpu_native_driver_info(uint32_t context_type, VgpuNativeDriverInfo* out) {
  VgpuNativeDriverInfo info;
  switch (context_type) {
    case kDrmContextMsm:
      info = {context_type, kAlign4, kMsmCcmdLast, MsmShmem::kBytes, static_cast<int32_t>(MsmShmem::kAsyncError)};
      break;
    case kDrmContextAmdgpu:
      info = {context_type, kAlign8, kAmdgpuCcmdCsQueryFenceStatus + 1, AmdvgpuShmem::kBytes, static_cast<int32_t>(AmdvgpuShmem::kAsyncError)};
      break;
    case kDrmContextI915:
      info = {context_type, kAlign4, kI915CcmdGemExecbuffer2V3 + 1, I915Shmem::kBytes, -1};
      break;
    case kDrmContextAsahi:
      info = {context_type, kAlign4, kAsahiCcmdGemBindObject + 1, AsahiShmem::kBytes, static_cast<int32_t>(AsahiShmem::kAsyncError)};
      break;
    default:
      return false;   // panfrost and panthor do not use the device (section 10 step 1), others are unknown
  }
  *out = info;
  return true;
}

// ---------------------------------------------------------------- VgpuNativeRequest

bool VgpuNativeRequest::begin(uint32_t command, uint32_t fixed_bytes, uint32_t response_bytes) {
  bytes_.clear();
  built_ = failed_ = submit_ = false;
  blob_id_ = 0;
  seqno_ = rsp_off_ = 0;
  command_ = command;
  response_bytes_ = vgpu_native_response_size(response_bytes);
  if (fixed_bytes < kHeaderBytes || fixed_bytes > kMaxBytes || response_bytes > kMaxBytes) [[unlikely]] {
    failed_ = true;
    return false;
  }
  if (!bytes_.put_zeros(fixed_bytes)) [[unlikely]] {
    failed_ = true;
    return false;
  }
  put32(VdrmCcmdReq::kCmd, command);
  return true;
}

void VgpuNativeRequest::put32(uint32_t offset, uint32_t value) {
  if (!bytes_.patch32(offset, value)) [[unlikely]] failed_ = true;
}

void VgpuNativeRequest::put64(uint32_t offset, uint64_t value) {
  put32(offset, static_cast<uint32_t>(value));
  if (offset > UINT32_MAX - 4) [[unlikely]] {
    failed_ = true;
    return;
  }
  put32(offset + 4, static_cast<uint32_t>(value >> 32));
}

bool VgpuNativeRequest::append(ConstByteView payload) {
  if (failed_ || payload.size() > kMaxBytes - bytes_.size() || !bytes_.append(payload)) [[unlikely]] {
    failed_ = true;
    return false;
  }
  return true;
}

bool VgpuNativeRequest::finish(uint32_t alignment) {
  if (failed_ || bytes_.size() < kHeaderBytes || alignment == 0 || (alignment & (alignment - 1)) != 0) [[unlikely]] return false;
  const uint64_t padded = (bytes_.size() + alignment - 1) & ~uint64_t{alignment - 1};
  if (padded > kMaxBytes || !bytes_.put_zeros(padded - bytes_.size())) [[unlikely]] {
    failed_ = true;
    return false;
  }
  put32(VdrmCcmdReq::kLen, static_cast<uint32_t>(bytes_.size()));
  built_ = !failed_;
  return built_;
}

void VgpuNativeRequest::stamp(uint32_t seqno, uint32_t rsp_off) {
  seqno_ = seqno;
  rsp_off_ = rsp_off;
  put32(VdrmCcmdReq::kSeqno, seqno);
  put32(VdrmCcmdReq::kRspOff, rsp_off);
}

namespace vgpu_native {

namespace {
bool done(VgpuNativeRequest& r, uint32_t alignment) { return r.finish(alignment); }
// The payload after the fixed part, padded to 4 (section 10 step 4: names and uploads).
bool payload(VgpuNativeRequest& r, ConstByteView bytes) {
  if (!r.append(bytes)) [[unlikely]] return false;
  const uint32_t pad = (4u - (static_cast<uint32_t>(bytes.size()) & 3u)) & 3u;
  static constexpr uint8_t kZeros[4] = {};
  return r.append(ConstByteView(kZeros, pad));
}
bool size_fits_u32(uint64_t bytes) { return bytes <= VgpuNativeRequest::kMaxBytes; }
}  // namespace

// ---------------------------------------------------------------- msm

bool msm_nop(VgpuNativeRequest& r) {
  return r.begin(kMsmCcmdNop, MsmCcmdNopReq::kBytes, 0) && done(r, kAlign4);
}

bool msm_ioctl_simple(VgpuNativeRequest& r, uint32_t ioctl, ConstByteView argument, uint32_t response_payload) {
  if (response_payload > VgpuNativeRequest::kMaxBytes - MsmCcmdIoctlSimpleRsp::kBytes) [[unlikely]] return false;
  if (!r.begin(kMsmCcmdIoctlSimple, MsmCcmdIoctlSimpleReq::kBytes, MsmCcmdIoctlSimpleRsp::kBytes + response_payload)) [[unlikely]] return false;
  r.put32(MsmCcmdIoctlSimpleReq::kCmd, ioctl);
  return payload(r, argument) && done(r, kAlign4);
}

bool msm_gem_new(VgpuNativeRequest& r, uint64_t iova, uint64_t size, uint32_t flags, uint32_t blob_id) {
  if (size == 0 || blob_id == 0) [[unlikely]] return false;   // blob_id 0 is the control page's
  if (!r.begin(kMsmCcmdGemNew, MsmCcmdGemNewReq::kBytes, 0)) [[unlikely]] return false;
  r.put64(MsmCcmdGemNewReq::kIova, iova);
  r.put64(MsmCcmdGemNewReq::kSize, size);
  r.put32(MsmCcmdGemNewReq::kFlags, flags);
  r.put32(MsmCcmdGemNewReq::kBlobId, blob_id);
  r.set_blob_id(blob_id);
  return done(r, kAlign4);
}

bool msm_gem_set_iova(VgpuNativeRequest& r, uint32_t res_id, uint64_t iova) {
  if (res_id == 0) [[unlikely]] return false;
  if (!r.begin(kMsmCcmdGemSetIova, MsmCcmdGemSetIovaReq::kBytes, 0)) [[unlikely]] return false;
  r.put64(MsmCcmdGemSetIovaReq::kIova, iova);
  r.put32(MsmCcmdGemSetIovaReq::kResId, res_id);
  return done(r, kAlign4);
}

bool msm_gem_cpu_prep(VgpuNativeRequest& r, uint32_t res_id, uint32_t op) {
  if (res_id == 0) [[unlikely]] return false;
  if (!r.begin(kMsmCcmdGemCpuPrep, MsmCcmdGemCpuPrepReq::kBytes, MsmCcmdGemCpuPrepRsp::kBytes)) [[unlikely]] return false;
  r.put32(MsmCcmdGemCpuPrepReq::kResId, res_id);
  r.put32(MsmCcmdGemCpuPrepReq::kOp, op);
  return done(r, kAlign4);
}

bool msm_gem_set_name(VgpuNativeRequest& r, uint32_t res_id, ConstByteView name) {
  if (res_id == 0 || !size_fits_u32(name.size())) [[unlikely]] return false;
  if (!r.begin(kMsmCcmdGemSetName, MsmCcmdGemSetNameReq::kBytes, 0)) [[unlikely]] return false;
  r.put32(MsmCcmdGemSetNameReq::kResId, res_id);
  r.put32(MsmCcmdGemSetNameReq::kLen, static_cast<uint32_t>(name.size()));
  return payload(r, name) && done(r, kAlign4);
}

bool msm_gem_submit(VgpuNativeRequest& r, uint32_t flags, uint32_t queue_id, uint32_t nr_bos, uint32_t nr_cmds, uint32_t fence,
                    ConstByteView entries) {
  if (!r.begin(kMsmCcmdGemSubmit, MsmCcmdGemSubmitReq::kBytes, 0)) [[unlikely]] return false;
  r.put32(MsmCcmdGemSubmitReq::kFlags, flags);
  r.put32(MsmCcmdGemSubmitReq::kQueueId, queue_id);
  r.put32(MsmCcmdGemSubmitReq::kNrBos, nr_bos);
  r.put32(MsmCcmdGemSubmitReq::kNrCmds, nr_cmds);
  r.put32(MsmCcmdGemSubmitReq::kFence, fence);
  r.mark_submit();
  return payload(r, entries) && done(r, kAlign4);
}

bool msm_gem_upload(VgpuNativeRequest& r, uint32_t res_id, uint32_t offset, ConstByteView data) {
  if (res_id == 0 || data.empty() || !size_fits_u32(data.size())) [[unlikely]] return false;
  if (!r.begin(kMsmCcmdGemUpload, MsmCcmdGemUploadReq::kBytes, 0)) [[unlikely]] return false;
  r.put32(MsmCcmdGemUploadReq::kResId, res_id);
  r.put32(MsmCcmdGemUploadReq::kOff, offset);
  r.put32(MsmCcmdGemUploadReq::kLen, static_cast<uint32_t>(data.size()));
  return payload(r, data) && done(r, kAlign4);
}

bool msm_submitqueue_query(VgpuNativeRequest& r, uint32_t queue_id, uint32_t param, uint32_t length) {
  if (length > VgpuNativeRequest::kMaxBytes - MsmCcmdSubmitqueueQueryRsp::kBytes) [[unlikely]] return false;
  if (!r.begin(kMsmCcmdSubmitqueueQuery, MsmCcmdSubmitqueueQueryReq::kBytes, MsmCcmdSubmitqueueQueryRsp::kBytes + length)) [[unlikely]] return false;
  r.put32(MsmCcmdSubmitqueueQueryReq::kQueueId, queue_id);
  r.put32(MsmCcmdSubmitqueueQueryReq::kParam, param);
  r.put32(MsmCcmdSubmitqueueQueryReq::kLen, length);
  return done(r, kAlign4);
}

bool msm_wait_fence(VgpuNativeRequest& r, uint32_t queue_id, uint32_t fence) {
  if (!r.begin(kMsmCcmdWaitFence, MsmCcmdWaitFenceReq::kBytes, MsmCcmdWaitFenceRsp::kBytes)) [[unlikely]] return false;
  r.put32(MsmCcmdWaitFenceReq::kQueueId, queue_id);
  r.put32(MsmCcmdWaitFenceReq::kFence, fence);
  return done(r, kAlign4);
}

bool msm_set_debuginfo(VgpuNativeRequest& r, ConstByteView comm, ConstByteView cmdline) {
  if (!size_fits_u32(comm.size()) || !size_fits_u32(cmdline.size())) [[unlikely]] return false;
  if (!r.begin(kMsmCcmdSetDebuginfo, MsmCcmdSetDebuginfoReq::kBytes, 0)) [[unlikely]] return false;
  // Each string with its NUL: the host reads comm_len and cmdline_len bytes and expects them terminated.
  static constexpr uint8_t kNul[1] = {0};
  r.put32(MsmCcmdSetDebuginfoReq::kCommLen, static_cast<uint32_t>(comm.size()) + 1);
  r.put32(MsmCcmdSetDebuginfoReq::kCmdlineLen, static_cast<uint32_t>(cmdline.size()) + 1);
  return r.append(comm) && r.append(ConstByteView(kNul, 1)) && r.append(cmdline) && payload(r, ConstByteView(kNul, 1)) && done(r, kAlign4);
}

// ---------------------------------------------------------------- amdgpu

bool amdgpu_query_info(VgpuNativeRequest& r, ConstByteView drm_amdgpu_info, uint32_t response_payload) {
  if (drm_amdgpu_info.size() != kAmdgpuInfoBytes || response_payload == 0 ||
      response_payload > VgpuNativeRequest::kMaxBytes - AmdgpuCcmdQueryInfoRsp::kBytes) [[unlikely]]
    return false;
  if (!r.begin(kAmdgpuCcmdQueryInfo, AmdgpuCcmdQueryInfoReq::kInfo, AmdgpuCcmdQueryInfoRsp::kBytes + response_payload)) [[unlikely]] return false;
  return r.append(drm_amdgpu_info) && done(r, kAlign8);
}

bool amdgpu_gem_new(VgpuNativeRequest& r, uint64_t blob_id, uint64_t alloc_size, uint64_t phys_alignment, uint32_t preferred_heap,
                    uint64_t flags) {
  if (blob_id == 0 || alloc_size == 0) [[unlikely]] return false;
  if (!r.begin(kAmdgpuCcmdGemNew, AmdgpuCcmdGemNewReq::kBytes, 0)) [[unlikely]] return false;
  r.put64(AmdgpuCcmdGemNewReq::kBlobId, blob_id);
  r.put64(AmdgpuCcmdGemNewReq::kRAllocSize, alloc_size);
  r.put64(AmdgpuCcmdGemNewReq::kRPhysAlignment, phys_alignment);
  r.put32(AmdgpuCcmdGemNewReq::kRPreferredHeap, preferred_heap);
  r.put64(AmdgpuCcmdGemNewReq::kRFlags, flags);
  r.set_blob_id(blob_id);
  return done(r, kAlign8);
}

bool amdgpu_bo_va_op(VgpuNativeRequest& r, uint32_t res_id, uint32_t op, uint64_t va, uint64_t vm_map_size, uint64_t flags, bool sparse,
                     uint64_t offset) {
  if (!r.begin(kAmdgpuCcmdBoVaOp, AmdgpuCcmdBoVaOpReq::kBytes, AmdgpuCcmdRsp::kBytes)) [[unlikely]] return false;
  r.put64(AmdgpuCcmdBoVaOpReq::kVa, va);
  r.put64(AmdgpuCcmdBoVaOpReq::kVmMapSize, vm_map_size);
  r.put64(AmdgpuCcmdBoVaOpReq::kFlags, flags);
  r.put64(AmdgpuCcmdBoVaOpReq::kFlags2, sparse ? kAmdgpuCcmdBoVaOpSparseBo : 0u);
  r.put64(AmdgpuCcmdBoVaOpReq::kOffset, offset);
  r.put32(AmdgpuCcmdBoVaOpReq::kResId, res_id);
  r.put32(AmdgpuCcmdBoVaOpReq::kOp, op);
  return done(r, kAlign8);
}

bool amdgpu_cs_submit(VgpuNativeRequest& r, uint32_t ctx_id, uint32_t ring_idx, uint32_t num_chunks, ConstByteView chunks) {
  // The descriptors alone are num_chunks x 8 bytes (chunk_id, offset).
  if (num_chunks == 0 || num_chunks > kAmdgpuCcmdCsSubmitMaxNumChunks || chunks.size() < uint64_t{num_chunks} * 8) [[unlikely]] return false;
  if (!r.begin(kAmdgpuCcmdCsSubmit, AmdgpuCcmdCsSubmitReq::kBytes, AmdgpuCcmdRsp::kBytes)) [[unlikely]] return false;
  r.put32(AmdgpuCcmdCsSubmitReq::kCtxId, ctx_id);
  r.put32(AmdgpuCcmdCsSubmitReq::kNumChunks, num_chunks);
  r.put32(AmdgpuCcmdCsSubmitReq::kRingIdx, ring_idx);
  r.mark_submit();
  return r.append(chunks) && done(r, kAlign8);
}

bool amdgpu_set_metadata(VgpuNativeRequest& r, uint32_t res_id, uint64_t flags, uint64_t tiling_info, ConstByteView umd_metadata) {
  if (res_id == 0 || umd_metadata.size() > AmdgpuCcmdBoQueryInfoRsp::kInfoMetadataUmdMetadataBytes || (umd_metadata.size() & 3u) != 0) [[unlikely]]
    return false;
  if (!r.begin(kAmdgpuCcmdSetMetadata, AmdgpuCcmdSetMetadataReq::kBytes, AmdgpuCcmdRsp::kBytes)) [[unlikely]] return false;
  r.put64(AmdgpuCcmdSetMetadataReq::kFlags, flags);
  r.put64(AmdgpuCcmdSetMetadataReq::kTilingInfo, tiling_info);
  r.put32(AmdgpuCcmdSetMetadataReq::kResId, res_id);
  r.put32(AmdgpuCcmdSetMetadataReq::kSizeMetadata, static_cast<uint32_t>(umd_metadata.size()));
  return r.append(umd_metadata) && done(r, kAlign8);
}

bool amdgpu_bo_query_info(VgpuNativeRequest& r, uint32_t res_id) {
  if (res_id == 0) [[unlikely]] return false;
  if (!r.begin(kAmdgpuCcmdBoQueryInfo, AmdgpuCcmdBoQueryInfoReq::kBytes, AmdgpuCcmdBoQueryInfoRsp::kBytes)) [[unlikely]] return false;
  r.put32(AmdgpuCcmdBoQueryInfoReq::kResId, res_id);
  return done(r, kAlign8);
}

bool amdgpu_create_ctx(VgpuNativeRequest& r, int32_t priority) {
  if (!r.begin(kAmdgpuCcmdCreateCtx, AmdgpuCcmdCreateCtxReq::kBytes, AmdgpuCcmdCreateCtxRsp::kBytes)) [[unlikely]] return false;
  r.put32(AmdgpuCcmdCreateCtxReq::kPriority, static_cast<uint32_t>(priority));
  return done(r, kAlign8);
}

bool amdgpu_destroy_ctx(VgpuNativeRequest& r, uint32_t id) {
  if (!r.begin(kAmdgpuCcmdCreateCtx, AmdgpuCcmdCreateCtxReq::kBytes, AmdgpuCcmdCreateCtxRsp::kBytes)) [[unlikely]] return false;
  r.put32(AmdgpuCcmdCreateCtxReq::kId, id);
  r.put32(AmdgpuCcmdCreateCtxReq::kFlags, kAmdgpuCcmdCreateCtxDestroy);
  return done(r, kAlign8);
}

bool amdgpu_reserve_vmid(VgpuNativeRequest& r, bool unreserve) {
  if (!r.begin(kAmdgpuCcmdReserveVmid, AmdgpuCcmdReserveVmidReq::kBytes, AmdgpuCcmdRsp::kBytes)) [[unlikely]] return false;
  r.put64(AmdgpuCcmdReserveVmidReq::kFlags, unreserve ? kAmdgpuCcmdReserveVmidUnreserve : 0u);
  return done(r, kAlign8);
}

bool amdgpu_set_pstate(VgpuNativeRequest& r, uint32_t ctx_id, uint32_t op, uint32_t flags) {
  if (!r.begin(kAmdgpuCcmdSetPstate, AmdgpuCcmdSetPstateReq::kBytes, AmdgpuCcmdSetPstateRsp::kBytes)) [[unlikely]] return false;
  r.put32(AmdgpuCcmdSetPstateReq::kCtxId, ctx_id);
  r.put32(AmdgpuCcmdSetPstateReq::kOp, op);
  r.put32(AmdgpuCcmdSetPstateReq::kFlags, flags);
  return done(r, kAlign8);
}

bool amdgpu_cs_query_fence_status(VgpuNativeRequest& r, uint32_t ctx_id, uint32_t ip_type, uint32_t ip_instance, uint32_t ring, uint64_t fence,
                                  uint64_t timeout_ns, uint64_t flags) {
  if (!r.begin(kAmdgpuCcmdCsQueryFenceStatus, AmdgpuCcmdCsQueryFenceStatusReq::kBytes, AmdgpuCcmdCsQueryFenceStatusRsp::kBytes)) [[unlikely]]
    return false;
  r.put32(AmdgpuCcmdCsQueryFenceStatusReq::kCtxId, ctx_id);
  r.put32(AmdgpuCcmdCsQueryFenceStatusReq::kIpType, ip_type);
  r.put32(AmdgpuCcmdCsQueryFenceStatusReq::kIpInstance, ip_instance);
  r.put32(AmdgpuCcmdCsQueryFenceStatusReq::kRing, ring);
  r.put64(AmdgpuCcmdCsQueryFenceStatusReq::kFence, fence);
  r.put64(AmdgpuCcmdCsQueryFenceStatusReq::kTimeoutNs, timeout_ns);
  r.put64(AmdgpuCcmdCsQueryFenceStatusReq::kFlags, flags);
  return done(r, kAlign8);
}

// ---------------------------------------------------------------- i915

bool i915_ioctl_simple(VgpuNativeRequest& r, uint32_t ioctl, ConstByteView argument, uint32_t response_payload) {
  if (response_payload > VgpuNativeRequest::kMaxBytes - I915CcmdIoctlSimpleRsp::kBytes) [[unlikely]] return false;
  if (!r.begin(kI915CcmdIoctlSimple, I915CcmdIoctlSimpleReq::kBytes, I915CcmdIoctlSimpleRsp::kBytes + response_payload)) [[unlikely]] return false;
  r.put32(I915CcmdIoctlSimpleReq::kCmd, ioctl);
  return payload(r, argument) && done(r, kAlign4);
}

bool i915_getparam(VgpuNativeRequest& r, uint32_t param) {
  if (!r.begin(kI915CcmdGetparam, I915CcmdGetparamReq::kBytes, I915CcmdGetparamRsp::kBytes)) [[unlikely]] return false;
  r.put32(I915CcmdGetparamReq::kParam, param);
  return done(r, kAlign4);
}

bool i915_queryparam(VgpuNativeRequest& r, uint32_t query_id, uint32_t length, uint32_t flags) {
  if (length > VgpuNativeRequest::kMaxBytes - I915CcmdQueryparamRsp::kBytes) [[unlikely]] return false;
  if (!r.begin(kI915CcmdQueryparam, I915CcmdQueryparamReq::kBytes, I915CcmdQueryparamRsp::kBytes + length)) [[unlikely]] return false;
  r.put32(I915CcmdQueryparamReq::kQueryId, query_id);
  r.put32(I915CcmdQueryparamReq::kLength, length);
  r.put32(I915CcmdQueryparamReq::kFlags, flags);
  return done(r, kAlign4);
}

bool i915_gem_create(VgpuNativeRequest& r, uint64_t size, uint32_t blob_id) {
  if (size == 0 || blob_id == 0) [[unlikely]] return false;
  if (!r.begin(kI915CcmdGemCreate, I915CcmdGemCreateReq::kBytes, 0)) [[unlikely]] return false;
  r.put64(I915CcmdGemCreateReq::kSize, size);
  r.put32(I915CcmdGemCreateReq::kBlobId, blob_id);
  r.set_blob_id(blob_id);
  return done(r, kAlign4);
}

bool i915_gem_create_ext(VgpuNativeRequest& r, uint64_t size, uint32_t blob_id, uint32_t gem_flags, ConstByteView extensions) {
  if (size == 0 || blob_id == 0 || !size_fits_u32(extensions.size()) || (extensions.size() & 7u) != 0) [[unlikely]] return false;
  if (!r.begin(kI915CcmdGemCreateExt, I915CcmdGemCreateExtReq::kBytes, 0)) [[unlikely]] return false;
  r.put64(I915CcmdGemCreateExtReq::kSize, size);
  r.put32(I915CcmdGemCreateExtReq::kBlobId, blob_id);
  r.put32(I915CcmdGemCreateExtReq::kGemFlags, gem_flags);
  r.put32(I915CcmdGemCreateExtReq::kExtSize, static_cast<uint32_t>(extensions.size()));
  r.set_blob_id(blob_id);
  return r.append(extensions) && done(r, kAlign4);
}

bool i915_gem_context_create(VgpuNativeRequest& r, uint32_t flags, ConstByteView params) {
  if (!size_fits_u32(params.size()) || (params.size() & 7u) != 0) [[unlikely]] return false;
  if (!r.begin(kI915CcmdGemContextCreate, I915CcmdGemContextCreateReq::kBytes, I915CcmdGemContextCreateRsp::kBytes)) [[unlikely]] return false;
  r.put32(I915CcmdGemContextCreateReq::kFlags, flags);
  r.put32(I915CcmdGemContextCreateReq::kParamsSize, static_cast<uint32_t>(params.size()));
  return r.append(params) && done(r, kAlign4);
}

bool i915_gem_execbuffer2(VgpuNativeRequest& r, uint64_t flags, uint64_t context_id, uint32_t buffer_count, uint32_t batch_start_offset,
                          uint32_t batch_len, uint32_t relocs_count, ConstByteView objects) {
  if (buffer_count == 0) [[unlikely]] return false;   // the batch is the last object (uAPI)
  if (!r.begin(kI915CcmdGemExecbuffer2, I915CcmdGemExecbuffer2Req::kBytes, I915CcmdGemExecbuffer2Rsp::kBytes)) [[unlikely]] return false;
  r.put64(I915CcmdGemExecbuffer2Req::kFlags, flags);
  r.put64(I915CcmdGemExecbuffer2Req::kContextId, context_id);
  r.put32(I915CcmdGemExecbuffer2Req::kBufferCount, buffer_count);
  r.put32(I915CcmdGemExecbuffer2Req::kBatchStartOffset, batch_start_offset);
  r.put32(I915CcmdGemExecbuffer2Req::kBatchLen, batch_len);
  r.put32(I915CcmdGemExecbuffer2Req::kRelocsCount, relocs_count);
  r.mark_submit();
  return payload(r, objects) && done(r, kAlign4);
}

bool i915_gem_set_mmap_mode(VgpuNativeRequest& r, uint32_t res_id, uint32_t flags) {
  if (res_id == 0) [[unlikely]] return false;
  if (!r.begin(kI915CcmdGemSetMmapMode, I915CcmdGemSetMmapModeReq::kBytes, 0)) [[unlikely]] return false;
  r.put32(I915CcmdGemSetMmapModeReq::kResId, res_id);
  r.put32(I915CcmdGemSetMmapModeReq::kFlags, flags);
  return done(r, kAlign4);
}

bool i915_gem_busy(VgpuNativeRequest& r, uint32_t res_id) {
  if (res_id == 0) [[unlikely]] return false;
  if (!r.begin(kI915CcmdGemBusy, I915CcmdGemBusyReq::kBytes, I915CcmdGemBusyRsp::kBytes)) [[unlikely]] return false;
  r.put32(I915CcmdGemBusyReq::kResId, res_id);
  return done(r, kAlign4);
}

// ---------------------------------------------------------------- asahi

bool asahi_nop(VgpuNativeRequest& r) {
  return r.begin(kAsahiCcmdNop, AsahiCcmdNopReq::kBytes, 0) && done(r, kAlign4);
}

bool asahi_ioctl_simple(VgpuNativeRequest& r, uint32_t ioctl, ConstByteView argument, uint32_t response_payload) {
  if (response_payload > VgpuNativeRequest::kMaxBytes - AsahiCcmdIoctlSimpleRsp::kBytes) [[unlikely]] return false;
  if (!r.begin(kAsahiCcmdIoctlSimple, AsahiCcmdIoctlSimpleReq::kBytes, AsahiCcmdIoctlSimpleRsp::kBytes + response_payload)) [[unlikely]] return false;
  r.put32(AsahiCcmdIoctlSimpleReq::kCmd, ioctl);
  return payload(r, argument) && done(r, kAlign4);
}

bool asahi_get_params(VgpuNativeRequest& r, ConstByteView drm_asahi_get_params, uint32_t response_payload) {
  if (drm_asahi_get_params.size() != kAsahiGetParamsBytes || response_payload == 0 ||
      response_payload > VgpuNativeRequest::kMaxBytes - AsahiCcmdGetParamsRsp::kBytes) [[unlikely]]
    return false;
  if (!r.begin(kAsahiCcmdGetParams, AsahiCcmdGetParamsReq::kParams, AsahiCcmdGetParamsRsp::kBytes + response_payload)) [[unlikely]] return false;
  return r.append(drm_asahi_get_params) && done(r, kAlign4);
}

bool asahi_gem_new(VgpuNativeRequest& r, uint32_t flags, uint32_t bind_flags, uint32_t vm_id, uint32_t blob_id, uint64_t size, uint64_t addr) {
  if (size == 0 || blob_id == 0) [[unlikely]] return false;
  if (!r.begin(kAsahiCcmdGemNew, AsahiCcmdGemNewReq::kBytes, 0)) [[unlikely]] return false;
  r.put32(AsahiCcmdGemNewReq::kFlags, flags);
  r.put32(AsahiCcmdGemNewReq::kBindFlags, bind_flags);
  r.put32(AsahiCcmdGemNewReq::kVmId, vm_id);
  r.put32(AsahiCcmdGemNewReq::kBlobId, blob_id);
  r.put64(AsahiCcmdGemNewReq::kSize, size);
  r.put64(AsahiCcmdGemNewReq::kAddr, addr);
  r.set_blob_id(blob_id);
  return done(r, kAlign4);
}

bool asahi_vm_bind(VgpuNativeRequest& r, uint32_t vm_id, uint32_t stride, uint32_t count, ConstByteView binds) {
  if (count == 0 || stride == 0 || binds.size() != uint64_t{stride} * count) [[unlikely]] return false;
  if (!r.begin(kAsahiCcmdVmBind, AsahiCcmdVmBindReq::kBytes, 0)) [[unlikely]] return false;
  r.put32(AsahiCcmdVmBindReq::kVmId, vm_id);
  r.put32(AsahiCcmdVmBindReq::kStride, stride);
  r.put32(AsahiCcmdVmBindReq::kCount, count);
  return payload(r, binds) && done(r, kAlign4);
}

bool asahi_gem_bind_object(VgpuNativeRequest& r, ConstByteView drm_asahi_gem_bind_object) {
  if (drm_asahi_gem_bind_object.size() != kAsahiBindObjectBytes) [[unlikely]] return false;
  if (!r.begin(kAsahiCcmdGemBindObject, AsahiCcmdGemBindObjectReq::kBind, AsahiCcmdGemBindObjectRsp::kBytes)) [[unlikely]] return false;
  return r.append(drm_asahi_gem_bind_object) && done(r, kAlign4);
}

bool asahi_submit(VgpuNativeRequest& r, uint32_t flags, uint32_t queue_id, ConstByteView cmdbuf, ArrayView<const VgpuAsahiExtres> extres) {
  if (cmdbuf.empty() || !size_fits_u32(cmdbuf.size()) || extres.size() > VgpuNativeRequest::kMaxBytes / AsahiCcmdSubmitRes::kBytes) [[unlikely]]
    return false;
  for (const VgpuAsahiExtres& e : extres) {
    const uint32_t known = kAsahiExtresRead | kAsahiExtresWrite;
    if (e.res_id == 0 || e.flags == 0 || (e.flags & ~known) != 0) [[unlikely]] return false;
  }
  if (!r.begin(kAsahiCcmdSubmit, AsahiCcmdSubmitReq::kBytes, 0)) [[unlikely]] return false;
  r.put32(AsahiCcmdSubmitReq::kFlags, flags);
  r.put32(AsahiCcmdSubmitReq::kQueueId, queue_id);
  r.put32(AsahiCcmdSubmitReq::kCmdbufSize, static_cast<uint32_t>(cmdbuf.size()));
  r.put32(AsahiCcmdSubmitReq::kExtresCount, static_cast<uint32_t>(extres.size()));
  r.mark_submit();
  if (!payload(r, cmdbuf)) [[unlikely]] return false;
  for (const VgpuAsahiExtres& e : extres) {
    uint8_t entry[AsahiCcmdSubmitRes::kBytes] = {};
    ByteWriter out{ByteView(entry, sizeof(entry))};
    out.le32(e.res_id);
    out.le32(e.flags);
    if (!r.append(ConstByteView(entry, sizeof(entry)))) [[unlikely]] return false;
  }
  return done(r, kAlign4);
}

// ---------------------------------------------------------------- responses

namespace {
// The response's own len, bounded by what was copied out; false if shorter than `need`.
bool response_len(ConstByteView response, uint32_t need, uint32_t* len) {
  if (response.size() < VdrmCcmdRsp::kBytes) [[unlikely]] return false;
  ByteReader in(response);
  uint32_t l = in.le32();
  if (l > response.size()) l = static_cast<uint32_t>(response.size());
  if (l < need) [[unlikely]] return false;
  *len = l;
  return true;
}
uint32_t u32_at(ConstByteView v, uint32_t offset) {
  ByteReader in(v);
  (void)in.skip(offset);
  return in.le32();
}
uint64_t u64_at(ConstByteView v, uint32_t offset) {
  ByteReader in(v);
  (void)in.skip(offset);
  return in.le64();
}
}  // namespace

bool decode_ret(ConstByteView response, VgpuNativeReply* out) {
  uint32_t len = 0;
  if (!response_len(response, MsmCcmdIoctlSimpleRsp::kBytes, &len)) [[unlikely]] return false;
  out->ret = static_cast<int32_t>(u32_at(response, MsmCcmdIoctlSimpleRsp::kRet));
  out->payload = response.subview(MsmCcmdIoctlSimpleRsp::kPayload, len - MsmCcmdIoctlSimpleRsp::kPayload);
  return true;
}

bool decode_msm_submitqueue_query(ConstByteView response, VgpuMsmQueueReply* out) {
  uint32_t len = 0;
  if (!response_len(response, MsmCcmdSubmitqueueQueryRsp::kBytes, &len)) [[unlikely]] return false;
  out->ret = static_cast<int32_t>(u32_at(response, MsmCcmdSubmitqueueQueryRsp::kRet));
  out->out_len = u32_at(response, MsmCcmdSubmitqueueQueryRsp::kOutLen);
  const uint32_t room = len - MsmCcmdSubmitqueueQueryRsp::kPayload;
  out->payload = response.subview(MsmCcmdSubmitqueueQueryRsp::kPayload, out->out_len < room ? out->out_len : room);
  return true;
}

bool decode_i915_value(ConstByteView response, VgpuI915Reply* out) {
  uint32_t len = 0;
  if (!response_len(response, I915CcmdGetparamRsp::kBytes, &len)) [[unlikely]] return false;
  static_assert(I915CcmdGemContextCreateRsp::kRet == I915CcmdGetparamRsp::kRet && I915CcmdGemBusyRsp::kRet == I915CcmdGetparamRsp::kRet);
  static_assert(I915CcmdGemContextCreateRsp::kCtxId == I915CcmdGetparamRsp::kValue && I915CcmdGemBusyRsp::kBusy == I915CcmdGetparamRsp::kValue);
  out->ret = static_cast<int32_t>(u32_at(response, I915CcmdGetparamRsp::kRet));
  out->value = u32_at(response, I915CcmdGetparamRsp::kValue);
  out->payload = ConstByteView();
  return true;
}

bool decode_i915_queryparam(ConstByteView response, VgpuI915Reply* out) {
  uint32_t len = 0;
  if (!response_len(response, I915CcmdQueryparamRsp::kBytes, &len)) [[unlikely]] return false;
  out->ret = static_cast<int32_t>(u32_at(response, I915CcmdQueryparamRsp::kRet));
  const int32_t length = static_cast<int32_t>(u32_at(response, I915CcmdQueryparamRsp::kLength));
  out->value = static_cast<uint32_t>(length);
  const uint32_t room = len - I915CcmdQueryparamRsp::kPayload;
  // A negative length is the kernel's error for that query item: no data.
  const uint32_t take = length <= 0 ? 0u : (static_cast<uint32_t>(length) < room ? static_cast<uint32_t>(length) : room);
  out->payload = response.subview(I915CcmdQueryparamRsp::kPayload, take);
  return true;
}

bool decode_amdgpu_bo_query_info(ConstByteView response, VgpuAmdgpuBoInfo* out) {
  uint32_t len = 0;
  if (!response_len(response, AmdgpuCcmdBoQueryInfoRsp::kBytes, &len)) [[unlikely]] return false;
  out->ret = static_cast<int32_t>(u32_at(response, AmdgpuCcmdRsp::kRet));
  out->alloc_size = u64_at(response, AmdgpuCcmdBoQueryInfoRsp::kInfoAllocSize);
  out->phys_alignment = u64_at(response, AmdgpuCcmdBoQueryInfoRsp::kInfoPhysAlignment);
  out->preferred_heap = u32_at(response, AmdgpuCcmdBoQueryInfoRsp::kInfoPreferredHeap);
  out->alloc_flags = u64_at(response, AmdgpuCcmdBoQueryInfoRsp::kInfoAllocFlags);
  out->metadata_flags = u64_at(response, AmdgpuCcmdBoQueryInfoRsp::kInfoMetadataFlags);
  out->tiling_info = u64_at(response, AmdgpuCcmdBoQueryInfoRsp::kInfoMetadataTilingInfo);
  uint32_t size = u32_at(response, AmdgpuCcmdBoQueryInfoRsp::kInfoMetadataSizeMetadata);
  if (size > AmdgpuCcmdBoQueryInfoRsp::kInfoMetadataUmdMetadataBytes) size = AmdgpuCcmdBoQueryInfoRsp::kInfoMetadataUmdMetadataBytes;
  out->size_metadata = size;
  out->umd_metadata = response.subview(AmdgpuCcmdBoQueryInfoRsp::kInfoMetadataUmdMetadata, size);
  return true;
}

bool decode_amdgpu_value(ConstByteView response, VgpuAmdgpuValueReply* out) {
  uint32_t len = 0;
  static_assert(AmdgpuCcmdCreateCtxRsp::kCtxId == AmdgpuCcmdSetPstateRsp::kOutFlags &&
                AmdgpuCcmdCsQueryFenceStatusRsp::kExpired == AmdgpuCcmdSetPstateRsp::kOutFlags);
  if (!response_len(response, AmdgpuCcmdCreateCtxRsp::kBytes, &len)) [[unlikely]] return false;
  out->ret = static_cast<int32_t>(u32_at(response, AmdgpuCcmdRsp::kRet));
  out->value = u32_at(response, AmdgpuCcmdCreateCtxRsp::kCtxId);
  return true;
}

bool decode_asahi_bind_object(ConstByteView response, VgpuAmdgpuValueReply* out) {
  uint32_t len = 0;
  if (!response_len(response, AsahiCcmdGemBindObjectRsp::kBytes, &len)) [[unlikely]] return false;
  out->ret = static_cast<int32_t>(u32_at(response, AsahiCcmdGemBindObjectRsp::kRet));
  out->value = u32_at(response, AsahiCcmdGemBindObjectRsp::kObjectHandle);
  return true;
}

}  // namespace vgpu_native
}  // namespace hardware::virtio_gpu
