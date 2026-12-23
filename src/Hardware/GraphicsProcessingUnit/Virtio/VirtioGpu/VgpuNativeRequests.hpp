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

// The requests of the DRM native contexts (docs/Hardware/Virtual/VirtioGpu.md section 10 "DRM native contexts", and the layouts of
// VirtioGpu.NativeContext.md, generated into VgpuNativeTables.hpp): one builder per request of msm, amdgpu, i915 and asahi, and decoders of
// their responses. A request is the 16-byte vdrm header {cmd, len, seqno, rsp_off}, the driver's fixed part at the generated offsets, and a
// variable payload padded with zeros so that `len` is a multiple of the driver's request alignment (8 for amdgpu, 4 for the others: host check
// 2). seqno and rsp_off are left 0: VgpuNativeContext fills them in when the request is queued.
//
// A request knows the size of its response (the companion's *_rsp structure plus any variable payload the caller expects), rounded up to 8
// (section 10 step 5); 0 means the host writes none. Which requests are answered: those with a *_rsp structure in the companion; and for
// amdgpu also BO_VA_OP, SET_METADATA, CS_SUBMIT and RESERVE_VMID, which the host always answers with the bare amdgpu_ccmd_rsp {len, ret}
// (virglrenderer's amdgpu_renderer.c; the document does not say: see the status file), so a slot is reserved for them even when nobody waits.
//
// Payloads that are Linux DRM uAPI structures (drm_amdgpu_info, the msm submit entries, drm_asahi_get_params, drm_asahi_gem_bind_object, the
// i915 execbuffer objects) are the caller's bytes: the companion documents their size only where it embeds them (32 for drm_amdgpu_info, 24 for
// drm_asahi_get_params, 40 for drm_asahi_gem_bind_object, checked here). Fields are in native byte order (the companion's ABI note); the unit
// creates native contexts only with VIRGL, which it negotiates only on little-endian builds, so the little-endian writers are native order.
//
// i915 GEM_EXECBUFFER2_V2 (10) and _V3 (11) are numbered in the companion but have no layout there: they are refused (see the status file).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuNativeTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::virtio_gpu {

// The driver of a native context: VIRTGPU_DRM_CONTEXT_* (the capset's context_type).
enum class VgpuNativeDriver : uint8_t { Msm = 1, Amdgpu = 2, I915 = 3, Asahi = 4 };

// Facts of a driver's protocol (section 10 host checks 2, 3, 7 and the shared structures of the companion).
struct VgpuNativeDriverInfo {
  uint32_t context_type = 0;
  uint32_t request_alignment = 4;   // len and rsp_off multiples of this
  uint32_t command_count = 0;       // cmd must be below it (and not 0)
  uint32_t shared_bytes = 0;        // the driver's shared structure (msm_shmem, ...): the control page must hold it
  int32_t async_error_offset = -1;  // the shared async_error counter, -1 if the driver has none (i915)
};
[[nodiscard]] bool vgpu_native_driver_info(uint32_t context_type, VgpuNativeDriverInfo* out);

class VgpuNativeRequest {
 public:
  static constexpr uint32_t kHeaderBytes = wire::native::VdrmCcmdReq::kBytes;
  static constexpr uint32_t kMaxBytes = 4u << 20;   // one SUBMIT_3D (section 6)

  explicit VgpuNativeRequest(allocators::IAllocator& allocator) : bytes_(allocator) {}
  VgpuNativeRequest(const VgpuNativeRequest&) = delete;
  VgpuNativeRequest& operator=(const VgpuNativeRequest&) = delete;

  ConstByteView bytes() const { return bytes_.view(); }
  bool built() const { return built_; }
  uint32_t command() const { return command_; }
  uint32_t length() const { return static_cast<uint32_t>(bytes_.size()); }
  uint32_t response_bytes() const { return response_bytes_; }
  // A GPU submission (msm GEM_SUBMIT, amdgpu CS_SUBMIT, i915 GEM_EXECBUFFER2, asahi SUBMIT): sent on its own (section 10 step 8).
  bool is_submit() const { return submit_; }
  // The blob_id a "new BO" request names (0 for other requests): CREATE_BLOB must use the same (step 7).
  uint64_t blob_id() const { return blob_id_; }

  // Building (the builders below use these; usable directly for a request the builders do not cover). begin() writes the header and
  // `fixed_bytes` zeros; put*() write fields of the fixed part; append() adds payload; finish() pads to `alignment` and writes len.
  [[nodiscard]] bool begin(uint32_t command, uint32_t fixed_bytes, uint32_t response_bytes);
  void put32(uint32_t offset, uint32_t value);
  void put64(uint32_t offset, uint64_t value);
  [[nodiscard]] bool append(ConstByteView payload);
  [[nodiscard]] bool finish(uint32_t alignment);
  void mark_submit() { submit_ = true; }
  void set_blob_id(uint64_t id) { blob_id_ = id; }

  // The transport's part: the sequence number and response offset of the queued request.
  void stamp(uint32_t seqno, uint32_t rsp_off);
  uint32_t seqno() const { return seqno_; }
  uint32_t rsp_off() const { return rsp_off_; }

 private:
  ByteBuffer bytes_;
  uint32_t command_ = 0;
  uint32_t response_bytes_ = 0;
  uint32_t seqno_ = 0;
  uint32_t rsp_off_ = 0;
  uint64_t blob_id_ = 0;
  bool built_ = false;
  bool failed_ = false;
  bool submit_ = false;
};

// Rounds a response size up to 8 (section 10 step 5); 0 stays 0.
constexpr uint32_t vgpu_native_response_size(uint32_t bytes) { return (bytes + 7u) & ~7u; }

namespace vgpu_native {

// ---- msm (Adreno), request alignment 4
[[nodiscard]] bool msm_nop(VgpuNativeRequest& r);
// IOCTL_SIMPLE: the ioctl number and its argument structure; `response_payload` bytes of it come back after {len, ret}.
[[nodiscard]] bool msm_ioctl_simple(VgpuNativeRequest& r, uint32_t ioctl, ConstByteView argument, uint32_t response_payload);
// GEM_NEW: the GPU address chosen by the guest inside the capset's VA range, size, flags, and the blob_id of the CREATE_BLOB that follows.
[[nodiscard]] bool msm_gem_new(VgpuNativeRequest& r, uint64_t iova, uint64_t size, uint32_t flags, uint32_t blob_id);
// GEM_SET_IOVA: sets (or with iova 0 releases) the GPU address of an imported BO. 32 bytes (the host's packed layout, section 10).
[[nodiscard]] bool msm_gem_set_iova(VgpuNativeRequest& r, uint32_t res_id, uint64_t iova);
[[nodiscard]] bool msm_gem_cpu_prep(VgpuNativeRequest& r, uint32_t res_id, uint32_t op);
// GEM_SET_NAME: `name` as given (len = its size), padded to 4.
[[nodiscard]] bool msm_gem_set_name(VgpuNativeRequest& r, uint32_t res_id, ConstByteView name);
// GEM_SUBMIT: `entries` is nr_bos submit-BO entries (resource IDs in place of handles) followed by nr_cmds submit-command entries.
[[nodiscard]] bool msm_gem_submit(VgpuNativeRequest& r, uint32_t flags, uint32_t queue_id, uint32_t nr_bos, uint32_t nr_cmds, uint32_t fence,
                                  ConstByteView entries);
[[nodiscard]] bool msm_gem_upload(VgpuNativeRequest& r, uint32_t res_id, uint32_t offset, ConstByteView data);
[[nodiscard]] bool msm_submitqueue_query(VgpuNativeRequest& r, uint32_t queue_id, uint32_t param, uint32_t length);
[[nodiscard]] bool msm_wait_fence(VgpuNativeRequest& r, uint32_t queue_id, uint32_t fence);
// SET_DEBUGINFO: comm then cmdline, each with its terminating NUL counted in its length (as Mesa sends them: see the status file).
[[nodiscard]] bool msm_set_debuginfo(VgpuNativeRequest& r, ConstByteView comm, ConstByteView cmdline);

// ---- amdgpu, request alignment 8
inline constexpr uint32_t kAmdgpuInfoBytes = wire::native::AmdgpuCcmdQueryInfoReq::kInfoBytes;   // struct drm_amdgpu_info
[[nodiscard]] bool amdgpu_query_info(VgpuNativeRequest& r, ConstByteView drm_amdgpu_info, uint32_t response_payload);
[[nodiscard]] bool amdgpu_gem_new(VgpuNativeRequest& r, uint64_t blob_id, uint64_t alloc_size, uint64_t phys_alignment, uint32_t preferred_heap,
                                  uint64_t flags);
// BO_VA_OP: `sparse` sets SPARSE_BO in flags2 (the only bit the host accepts there).
[[nodiscard]] bool amdgpu_bo_va_op(VgpuNativeRequest& r, uint32_t res_id, uint32_t op, uint64_t va, uint64_t vm_map_size, uint64_t flags,
                                   bool sparse, uint64_t offset);
// CS_SUBMIT: `chunks` is num_chunks (chunk_id, offset) descriptors followed by the chunk data; at most 128 chunks.
[[nodiscard]] bool amdgpu_cs_submit(VgpuNativeRequest& r, uint32_t ctx_id, uint32_t ring_idx, uint32_t num_chunks, ConstByteView chunks);
// SET_METADATA: umd_metadata of size_metadata bytes (at most the 256 BO_QUERY_INFO can return).
[[nodiscard]] bool amdgpu_set_metadata(VgpuNativeRequest& r, uint32_t res_id, uint64_t flags, uint64_t tiling_info, ConstByteView umd_metadata);
[[nodiscard]] bool amdgpu_bo_query_info(VgpuNativeRequest& r, uint32_t res_id);
// CREATE_CTX: create with `priority`, or (destroy) destroy context `id` (flag DESTROY).
[[nodiscard]] bool amdgpu_create_ctx(VgpuNativeRequest& r, int32_t priority);
[[nodiscard]] bool amdgpu_destroy_ctx(VgpuNativeRequest& r, uint32_t id);
[[nodiscard]] bool amdgpu_reserve_vmid(VgpuNativeRequest& r, bool unreserve);
[[nodiscard]] bool amdgpu_set_pstate(VgpuNativeRequest& r, uint32_t ctx_id, uint32_t op, uint32_t flags);
[[nodiscard]] bool amdgpu_cs_query_fence_status(VgpuNativeRequest& r, uint32_t ctx_id, uint32_t ip_type, uint32_t ip_instance, uint32_t ring,
                                                uint64_t fence, uint64_t timeout_ns, uint64_t flags);

// ---- i915, request alignment 4
[[nodiscard]] bool i915_ioctl_simple(VgpuNativeRequest& r, uint32_t ioctl, ConstByteView argument, uint32_t response_payload);
[[nodiscard]] bool i915_getparam(VgpuNativeRequest& r, uint32_t param);
[[nodiscard]] bool i915_queryparam(VgpuNativeRequest& r, uint32_t query_id, uint32_t length, uint32_t flags);
[[nodiscard]] bool i915_gem_create(VgpuNativeRequest& r, uint64_t size, uint32_t blob_id);
[[nodiscard]] bool i915_gem_create_ext(VgpuNativeRequest& r, uint64_t size, uint32_t blob_id, uint32_t gem_flags, ConstByteView extensions);
[[nodiscard]] bool i915_gem_context_create(VgpuNativeRequest& r, uint32_t flags, ConstByteView params);
// GEM_EXECBUFFER2: `objects` is buffer_count exec objects then relocs_count relocations (uAPI layouts).
[[nodiscard]] bool i915_gem_execbuffer2(VgpuNativeRequest& r, uint64_t flags, uint64_t context_id, uint32_t buffer_count,
                                        uint32_t batch_start_offset, uint32_t batch_len, uint32_t relocs_count, ConstByteView objects);
[[nodiscard]] bool i915_gem_set_mmap_mode(VgpuNativeRequest& r, uint32_t res_id, uint32_t flags);
[[nodiscard]] bool i915_gem_busy(VgpuNativeRequest& r, uint32_t res_id);

// ---- asahi (Apple AGX), request alignment 4
inline constexpr uint32_t kAsahiGetParamsBytes = wire::native::AsahiCcmdGetParamsReq::kParamsBytes;       // struct drm_asahi_get_params
inline constexpr uint32_t kAsahiBindObjectBytes = wire::native::AsahiCcmdGemBindObjectReq::kBindBytes;    // struct drm_asahi_gem_bind_object
[[nodiscard]] bool asahi_nop(VgpuNativeRequest& r);
[[nodiscard]] bool asahi_ioctl_simple(VgpuNativeRequest& r, uint32_t ioctl, ConstByteView argument, uint32_t response_payload);
[[nodiscard]] bool asahi_get_params(VgpuNativeRequest& r, ConstByteView drm_asahi_get_params, uint32_t response_payload);
[[nodiscard]] bool asahi_gem_new(VgpuNativeRequest& r, uint32_t flags, uint32_t bind_flags, uint32_t vm_id, uint32_t blob_id, uint64_t size,
                                 uint64_t addr);
// VM_BIND: `count` bind operations of `stride` bytes each.
[[nodiscard]] bool asahi_vm_bind(VgpuNativeRequest& r, uint32_t vm_id, uint32_t stride, uint32_t count, ConstByteView binds);
[[nodiscard]] bool asahi_gem_bind_object(VgpuNativeRequest& r, ConstByteView drm_asahi_gem_bind_object);
struct VgpuAsahiExtres {
  uint32_t res_id = 0;
  uint32_t flags = 0;   // wire::native::kAsahiExtresRead / kAsahiExtresWrite
};
// SUBMIT: the command buffer of cmdbuf_size bytes, then extres_count {res_id, flags}.
[[nodiscard]] bool asahi_submit(VgpuNativeRequest& r, uint32_t flags, uint32_t queue_id, ConstByteView cmdbuf, ArrayView<const VgpuAsahiExtres> extres);

// ---- responses (the bytes VgpuNativeContext::execute() copied out). Every decoder checks the response's own len (at least the structure
// the caller expects) and returns false for a shorter one.
struct VgpuNativeReply {
  int32_t ret = 0;
  ConstByteView payload;       // the variable part (ioctl argument, query data), as long as the host's len allows
};
// {len, ret, payload[]}: msm IOCTL_SIMPLE / GEM_CPU_PREP / WAIT_FENCE, i915 IOCTL_SIMPLE / GEM_EXECBUFFER2, asahi IOCTL_SIMPLE /
// GET_PARAMS, and amdgpu's bare amdgpu_ccmd_rsp and QUERY_INFO.
[[nodiscard]] bool decode_ret(ConstByteView response, VgpuNativeReply* out);
struct VgpuMsmQueueReply {
  int32_t ret = 0;
  uint32_t out_len = 0;
  ConstByteView payload;
};
[[nodiscard]] bool decode_msm_submitqueue_query(ConstByteView response, VgpuMsmQueueReply* out);
// i915 GETPARAM / GEM_CONTEXT_CREATE / GEM_BUSY ({len, pad, ret, value}) and QUERYPARAM ({len, pad, ret, length, payload}).
struct VgpuI915Reply {
  int32_t ret = 0;
  uint32_t value = 0;          // value, ctx_id, busy, or length
  ConstByteView payload;       // QUERYPARAM only
};
[[nodiscard]] bool decode_i915_value(ConstByteView response, VgpuI915Reply* out);
[[nodiscard]] bool decode_i915_queryparam(ConstByteView response, VgpuI915Reply* out);
struct VgpuAmdgpuBoInfo {
  int32_t ret = 0;
  uint64_t alloc_size = 0, phys_alignment = 0, alloc_flags = 0, metadata_flags = 0, tiling_info = 0;
  uint32_t preferred_heap = 0, size_metadata = 0;
  ConstByteView umd_metadata;  // size_metadata bytes (at most 256)
};
[[nodiscard]] bool decode_amdgpu_bo_query_info(ConstByteView response, VgpuAmdgpuBoInfo* out);
// amdgpu CREATE_CTX (ctx_id), SET_PSTATE (out_flags), CS_QUERY_FENCE_STATUS (expired): {len, ret, value, pad}.
struct VgpuAmdgpuValueReply {
  int32_t ret = 0;
  uint32_t value = 0;
};
[[nodiscard]] bool decode_amdgpu_value(ConstByteView response, VgpuAmdgpuValueReply* out);
// asahi GEM_BIND_OBJECT: {len, ret, object_handle}.
[[nodiscard]] bool decode_asahi_bind_object(ConstByteView response, VgpuAmdgpuValueReply* out);

}  // namespace vgpu_native
}  // namespace hardware::virtio_gpu
