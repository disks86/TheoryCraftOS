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

// The virgl command stream (docs/Hardware/Virtual/VirtioGpu.md section 11, the VirglProtocol companion): the encoder of one virgl
// context's SUBMIT_3D buffers, and the validator the unit runs over a finished buffer.
//
// Encoding (section 11, "Encoding"): a header dword (opcode 7:0, object type 15:8, payload dwords 31:16) per command, payloads of at most
// 65532 dwords, a buffer of at most 64K + 1024 dwords. With the host's TRANSFER capability the first 1024 dwords of every buffer are the
// transfer area: queued TRANSFER3D commands from dword 0, the rest skipped by END_TRANSFERS of length (remaining - 1), none when the
// transfers fill it exactly; the normal commands start at dword 1024. Every buffer's normal part starts with SET_SUB_CTX naming the
// stream's sub-context. A buffer with nothing after SET_SUB_CTX, no transfers and no fence wanted is not submitted.
//
// Every command is checked before it enters the buffer, so that the host never sees one it would answer with ILLEGAL_CMD_BUFFER (which
// puts the whole context in a sticky error state, section 11 "Host error handling"): the opcode is below MAX_COMMANDS, the payload has the
// documented shape (the fixed lengths and per-element strides of the opcode table and the VirglProtocol companion), shader stages are at
// most COMPUTE, counts are within the limits the caps report, and an optional command is sent only when the host's capability bits say
// it has it (the gating table is in VgpuVirglStream.cpp). Floats are passed as their IEEE bit patterns, 64-bit values low dword first.
//
// Storage: two DMA buffers of the maximum size. A finished buffer of up to VgpuContexts::kInlineStream bytes is copied into the request
// slot and its storage is free at once; a larger one is sent from its DMA memory, and that buffer is not written again until the
// submission's fence completed (waited for, 5 s, when the encoder comes back to it).
//
// Not thread-safe: one stream belongs to one Gallium-like context (callers serialize, as ScheduledDevice does).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsetLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirglTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::virtio_gpu {

enum class VgpuVirglStatus : uint8_t {
  Ok,
  Full,          // the command does not fit the rest of this buffer (or the transfer area): flush and repeat it
  BadArgument,   // a shape or value the host would refuse
  Unsupported,   // the host lacks the capability the command needs
  NotReady,      // initialize() failed, or the next buffer is still owned by an unfinished submission
  Busy,          // a submission's buffer did not complete within the wait
  SubmitFailed,  // SUBMIT_3D was refused by the unit or the device (see the VgpuStatus)
};
const char* vgpu_virgl_status_name(VgpuVirglStatus status);

struct VgpuVirglBox {
  uint32_t x = 0, y = 0, z = 0, w = 0, h = 0, d = 0;
};

// TRANSFER3D (op 43) in the transfer area, or COPY_TRANSFER3D (op 45).
struct VgpuVirglTransfer {
  uint32_t resource = 0, level = 0, usage = 0;
  uint32_t stride = 0, layer_stride = 0;   // section 11: an explicit stride only at level 0 with depth 1, never a layer stride
  VgpuVirglBox box;
  uint32_t offset = 0;       // TRANSFER3D: data offset in the backing; COPY_TRANSFER3D: source offset
  bool to_host = true;       // TRANSFER3D direction 1 (to host) or 2 (from host); COPY_TRANSFER3D: false sets READ_FROM_HOST
  uint32_t source = 0;       // COPY_TRANSFER3D: the staging resource
  bool synchronized = false; // COPY_TRANSFER3D flag bit 0
};

struct VgpuVirglViewport {
  uint32_t scale[3] = {}, translate[3] = {};   // float bits
};
struct VgpuVirglScissor {
  uint32_t minx = 0, miny = 0, maxx = 0, maxy = 0;   // 16 bits each
};
struct VgpuVirglVertexBuffer {
  uint32_t stride = 0, offset = 0, resource = 0;
};
struct VgpuVirglBufferBinding {   // shader buffers and atomic buffers
  uint32_t offset = 0, length = 0, resource = 0;
};
struct VgpuVirglImage {   // SET_SHADER_IMAGES: all five 0 for an unbound slot
  uint32_t format = 0, access = 0, layer_offset = 0, level_size = 0, resource = 0;
};
struct VgpuVirglVertexElement {
  uint32_t src_offset = 0, instance_divisor = 0, vertex_buffer_index = 0, src_format = 0;
};

struct VgpuVirglDraw {
  uint32_t start = 0, count = 0, mode = 0, indexed = 0, instance_count = 1, index_bias = 0, start_instance = 0;
  uint32_t primitive_restart = 0, restart_index = 0, min_index = 0, max_index = 0, count_from_stream_output = 0;
  bool tess = false;               // + vertices_per_patch, drawid (14 dwords)
  uint32_t vertices_per_patch = 0, drawid = 0;
  bool indirect = false;           // + the six indirect parameters (20 dwords)
  uint32_t indirect_resource = 0, indirect_offset = 0, indirect_stride = 0, indirect_draw_count = 0;
  uint32_t indirect_draw_count_offset = 0, indirect_draw_count_resource = 0;
};

struct VgpuVirglBlitSide {
  uint32_t resource = 0, level = 0, format = 0;
  VgpuVirglBox box;
};
struct VgpuVirglBlit {
  uint32_t mask = 0, filter = 0;
  bool scissor_enable = false, render_condition = false, alpha_blend = false;
  VgpuVirglScissor scissor;
  VgpuVirglBlitSide dst, src;
};

// SAMPLER_VIEW (object 6). For a buffer: first_element/last_element; for a texture: first/last layer (or the plane index) and levels.
struct VgpuVirglSamplerView {
  uint32_t handle = 0, resource = 0, format = 0, target = 0;
  bool buffer = false;
  uint32_t first_element = 0, last_element = 0;
  uint32_t first_layer = 0, last_layer = 0, first_level = 0, last_level = 0;
  uint32_t swizzle_r = 0, swizzle_g = 1, swizzle_b = 2, swizzle_a = 3;
};

// One stream output of a shader: the packed dword (register, start component, components, buffer, dst offset) and its stream.
struct VgpuVirglStreamOutput {
  uint32_t register_index = 0, start_component = 0, num_components = 0, output_buffer = 0, dst_offset = 0, stream = 0;
};

// CREATE_OBJECT SHADER: the TGSI text (without its NUL; the encoder adds it) and the stream-output description.
struct VgpuVirglShader {
  static constexpr uint32_t kMaxOutputs = 64;
  uint32_t handle = 0, stage = 0;
  uint32_t num_tokens = 0;                 // the TGSI token count; the encoder adds one per BARRIER (section 11)
  StringView text;
  uint32_t compute_shared_memory = 0;      // compute only
  uint32_t strides[4] = {};
  ArrayView<const VgpuVirglStreamOutput> outputs;
};

// PIPE_RESOURCE_CREATE (op 48): the 12-dword command stream of a HOST3D CREATE_BLOB (section 11, "Resource creation").
struct VgpuVirglPipeResource {
  uint32_t target = 0, format = 0, bind = 0, width = 0, height = 0, depth = 1, array_size = 1, last_level = 0, nr_samples = 0;
  uint32_t flags = 0, blob_id = 0;
};

// The codec of CREATE_VIDEO_CODEC, in host numbers (VgpuVirglVideo.hpp).
struct VgpuVirglVideoCodec {
  uint32_t handle = 0, profile = 0, entrypoint = 0, chroma_format = 0, level = 0, width = 0, height = 0;
  uint32_t max_references = 0;   // sent only to a host whose host_feature_check_version is 14 or newer (section 16)
};

// Result of the validator.
struct VgpuVirglCheck {
  bool ok = false;
  uint32_t commands = 0;      // commands walked before the end or the first bad one
  uint32_t bad_dword = 0;     // the header dword index of the first bad command
};

class VgpuVirglStream {
 public:
  static constexpr uint32_t kTransferAreaDwords = 1024;
  static constexpr uint32_t kMaxBufferDwords = 65536 + kTransferAreaDwords;
  static constexpr uint32_t kMaxPayloadDwords = wire::virgl::kCmd0MaxDwords;
  static constexpr uint32_t kBuffers = 2;
  static constexpr uint64_t kWaitUs = 5'000'000;
  static constexpr uint32_t kMaxSamplers = 32;
  static constexpr uint32_t kMaxShaderBuffers = 32;
  static constexpr uint32_t kMaxImages = 32;
  static constexpr uint32_t kVideoCodecMaxRefVersion = 14;   // section 16: the host feature-check version that takes 8 dwords
  static constexpr uint32_t kMaxViewports = 16;
  static constexpr uint32_t kMaxVertexBuffers = 32;
  static constexpr uint32_t kMaxStreamoutTargets = 4;

  VgpuVirglStream(allocators::IAllocator& allocator, const VgpuVirglCaps& caps, uint32_t sub_ctx)
      : allocator_(allocator), caps_(caps), sub_ctx_(sub_ctx) {}
  VgpuVirglStream(const VgpuVirglStream&) = delete;
  VgpuVirglStream& operator=(const VgpuVirglStream&) = delete;

  // Allocates the two buffers and starts the first.
  [[nodiscard]] bool initialize();
  bool transfer_area() const { return caps_.has(wire::virgl_caps::kCapTransfer); }
  uint32_t sub_ctx() const { return sub_ctx_; }

  // One command as it is: opcode, object type (CREATE/BIND/DESTROY_OBJECT, else 0) and payload, checked as described above. TRANSFER3D,
  // END_TRANSFERS and SET_SUB_CTX are the encoder's own and are refused here (queue_transfer(), the sub-context of the constructor).
  [[nodiscard]] VgpuVirglStatus command(uint32_t opcode, uint32_t object, ArrayView<const uint32_t> payload);

  // Typed commands (section 11 opcode table and the companion's parameter indices).
  [[nodiscard]] VgpuVirglStatus create_sub_ctx(uint32_t id) { return single(wire::virgl::kCcmdCreateSubCtx, id); }
  [[nodiscard]] VgpuVirglStatus destroy_sub_ctx(uint32_t id) { return single(wire::virgl::kCcmdDestroySubCtx, id); }
  [[nodiscard]] VgpuVirglStatus bind_object(uint32_t object, uint32_t handle);
  [[nodiscard]] VgpuVirglStatus destroy_object(uint32_t object, uint32_t handle);
  // CREATE_OBJECT of BLEND, RASTERIZER, DSA, SAMPLER_STATE (state packed by the caller with the companion's encoders), QUERY,
  // STREAMOUT_TARGET: `state` is everything after the handle.
  [[nodiscard]] VgpuVirglStatus create_object(uint32_t object, uint32_t handle, ArrayView<const uint32_t> state);
  [[nodiscard]] VgpuVirglStatus create_surface(uint32_t handle, uint32_t resource, uint32_t format, uint32_t level, uint32_t first_layer,
                                               uint32_t last_layer, uint32_t samples = 0);
  [[nodiscard]] VgpuVirglStatus create_sampler_view(const VgpuVirglSamplerView& view);
  [[nodiscard]] VgpuVirglStatus create_vertex_elements(uint32_t handle, ArrayView<const VgpuVirglVertexElement> elements);
  // Writes the shader's CREATE_OBJECT packets from byte *sent of the NUL-terminated text (0 for a new shader) as far as the buffer allows.
  // Ok: all written (*sent = the text length plus one). Full: flush, then call again with the same *sent.
  [[nodiscard]] VgpuVirglStatus create_shader(const VgpuVirglShader& shader, uint32_t* sent);
  // Instructions whose opcode is BARRIER in a TGSI text (the extra tokens create_shader adds).
  static uint32_t barrier_count(StringView tgsi);

  [[nodiscard]] VgpuVirglStatus set_viewport_states(uint32_t start_slot, ArrayView<const VgpuVirglViewport> viewports);
  [[nodiscard]] VgpuVirglStatus set_framebuffer_state(uint32_t zsurf, ArrayView<const uint32_t> cbufs);
  [[nodiscard]] VgpuVirglStatus set_framebuffer_state_no_attach(uint32_t width, uint32_t height, uint32_t layers, uint32_t samples);
  [[nodiscard]] VgpuVirglStatus set_vertex_buffers(ArrayView<const VgpuVirglVertexBuffer> buffers);
  [[nodiscard]] VgpuVirglStatus clear(uint32_t buffers, const uint32_t color[4], uint64_t depth_bits, uint32_t stencil);
  [[nodiscard]] VgpuVirglStatus clear_surface(uint32_t flags, uint32_t surface, const uint32_t color[4], uint32_t x, uint32_t y,
                                              uint32_t width, uint32_t height);
  [[nodiscard]] VgpuVirglStatus clear_texture(uint32_t resource, uint32_t level, const VgpuVirglBox& box, const uint32_t data[4]);
  [[nodiscard]] VgpuVirglStatus draw_vbo(const VgpuVirglDraw& draw);
  [[nodiscard]] VgpuVirglStatus set_sampler_views(uint32_t stage, uint32_t start_slot, ArrayView<const uint32_t> views);
  [[nodiscard]] VgpuVirglStatus bind_sampler_states(uint32_t stage, uint32_t start_slot, ArrayView<const uint32_t> states);
  // resource 0 unbinds (1 dword); otherwise index_size and offset follow.
  [[nodiscard]] VgpuVirglStatus set_index_buffer(uint32_t resource, uint32_t index_size, uint32_t offset);
  [[nodiscard]] VgpuVirglStatus set_constant_buffer(uint32_t stage, uint32_t index, ArrayView<const uint32_t> constants);
  [[nodiscard]] VgpuVirglStatus set_uniform_buffer(uint32_t stage, uint32_t index, uint32_t offset, uint32_t length, uint32_t resource);
  [[nodiscard]] VgpuVirglStatus set_stencil_ref(uint32_t front, uint32_t back);
  [[nodiscard]] VgpuVirglStatus set_blend_color(const uint32_t color[4]);
  [[nodiscard]] VgpuVirglStatus set_scissor_states(uint32_t start_slot, ArrayView<const VgpuVirglScissor> scissors);
  [[nodiscard]] VgpuVirglStatus blit(const VgpuVirglBlit& blit);
  [[nodiscard]] VgpuVirglStatus resource_copy_region(uint32_t dst, uint32_t dst_level, uint32_t dx, uint32_t dy, uint32_t dz,
                                                     uint32_t src, uint32_t src_level, const VgpuVirglBox& src_box);
  [[nodiscard]] VgpuVirglStatus begin_query(uint32_t handle) { return single(wire::virgl::kCcmdBeginQuery, handle); }
  [[nodiscard]] VgpuVirglStatus end_query(uint32_t handle) { return single(wire::virgl::kCcmdEndQuery, handle); }
  [[nodiscard]] VgpuVirglStatus get_query_result(uint32_t handle, bool wait);
  [[nodiscard]] VgpuVirglStatus get_query_result_qbo(uint32_t handle, uint32_t qbo_resource, bool wait, uint32_t result_type,
                                                     uint32_t offset, int32_t index);
  [[nodiscard]] VgpuVirglStatus set_polygon_stipple(const uint32_t pattern[32]);
  [[nodiscard]] VgpuVirglStatus set_clip_state(const uint32_t planes[32]);
  [[nodiscard]] VgpuVirglStatus set_sample_mask(uint32_t mask) { return single(wire::virgl::kCcmdSetSampleMask, mask); }
  [[nodiscard]] VgpuVirglStatus set_streamout_targets(uint32_t append_bitmask, ArrayView<const uint32_t> targets);
  [[nodiscard]] VgpuVirglStatus set_render_condition(uint32_t query, uint32_t condition, uint32_t mode);
  [[nodiscard]] VgpuVirglStatus bind_shader(uint32_t handle, uint32_t stage);
  [[nodiscard]] VgpuVirglStatus set_tess_state(const uint32_t outer[4], const uint32_t inner[2]);
  [[nodiscard]] VgpuVirglStatus set_min_samples(uint32_t count) { return single(wire::virgl::kCcmdSetMinSamples, count); }
  [[nodiscard]] VgpuVirglStatus set_shader_buffers(uint32_t stage, uint32_t start_slot, ArrayView<const VgpuVirglBufferBinding> buffers);
  [[nodiscard]] VgpuVirglStatus set_shader_images(uint32_t stage, uint32_t start_slot, ArrayView<const VgpuVirglImage> images);
  [[nodiscard]] VgpuVirglStatus memory_barrier(uint32_t flags) { return single(wire::virgl::kCcmdMemoryBarrier, flags); }
  [[nodiscard]] VgpuVirglStatus launch_grid(const uint32_t block[3], const uint32_t grid[3], uint32_t indirect_resource,
                                            uint32_t indirect_offset);
  [[nodiscard]] VgpuVirglStatus texture_barrier(uint32_t flags) { return single(wire::virgl::kCcmdTextureBarrier, flags); }
  [[nodiscard]] VgpuVirglStatus set_atomic_buffers(uint32_t start_slot, ArrayView<const VgpuVirglBufferBinding> buffers);
  [[nodiscard]] VgpuVirglStatus set_debug_flags(StringView flags);
  [[nodiscard]] VgpuVirglStatus set_tweaks(uint32_t id, uint32_t value);
  [[nodiscard]] VgpuVirglStatus copy_transfer3d(const VgpuVirglTransfer& transfer);
  [[nodiscard]] VgpuVirglStatus pipe_resource_set_type(uint32_t resource, uint32_t format, uint32_t bind, uint32_t width, uint32_t height,
                                                       uint32_t usage, uint64_t modifier, ArrayView<const uint32_t> strides,
                                                       ArrayView<const uint32_t> offsets);
  [[nodiscard]] VgpuVirglStatus get_memory_info(uint32_t resource) { return single(wire::virgl::kCcmdGetMemoryInfo, resource); }
  [[nodiscard]] VgpuVirglStatus emit_string_marker(StringView marker);
  [[nodiscard]] VgpuVirglStatus link_shader(const uint32_t handles[6]);
  [[nodiscard]] VgpuVirglStatus get_pipe_resource_layout(uint32_t output, uint32_t resource);
  [[nodiscard]] VgpuVirglStatus query_gbm_format_modifier(uint32_t output) {
    return single(wire::virgl::kCcmdQueryGbmFormatModifier, output);
  }

  // Video (section 13; implemented in VgpuVirglVideo.cpp). Host numbers; the host's codec checks and the caps entry are checked first;
  // CREATE_VIDEO_CODEC carries max_references only for a host of feature-check version 14 or newer.
  [[nodiscard]] VgpuVirglStatus create_video_codec(const VgpuVirglVideoCodec& codec);
  [[nodiscard]] VgpuVirglStatus destroy_video_codec(uint32_t handle);
  [[nodiscard]] VgpuVirglStatus create_video_buffer(uint32_t handle, uint32_t format, uint32_t width, uint32_t height,
                                                    ArrayView<const uint32_t> planes);
  [[nodiscard]] VgpuVirglStatus destroy_video_buffer(uint32_t handle);
  [[nodiscard]] VgpuVirglStatus begin_frame(uint32_t codec, uint32_t buffer);
  [[nodiscard]] VgpuVirglStatus decode_bitstream(uint32_t codec, uint32_t buffer, uint32_t descriptor, uint32_t bitstream, uint32_t bytes);
  [[nodiscard]] VgpuVirglStatus encode_bitstream(uint32_t codec, uint32_t source, uint32_t destination, uint32_t descriptor,
                                                 uint32_t feedback);
  [[nodiscard]] VgpuVirglStatus end_frame(uint32_t codec, uint32_t buffer);

  // TRANSFER3D into the transfer area (needs the TRANSFER capability). Full: the area is full, flush first.
  [[nodiscard]] VgpuVirglStatus queue_transfer(const VgpuVirglTransfer& transfer);

  // The 12 dwords (header and 11 parameters) of a PIPE_RESOURCE_CREATE for a HOST3D CREATE_BLOB.
  [[nodiscard]] static bool pipe_resource_create(const VgpuVirglPipeResource& resource, ArrayView<uint32_t> out);

  // True when nothing would be submitted without a fence: nothing after SET_SUB_CTX and no transfer queued.
  bool empty() const;
  // Transfers queued and dwords used after SET_SUB_CTX.
  uint32_t transfers() const { return transfers_; }
  uint32_t command_dwords() const;
  // The finished buffer (laid out, END_TRANSFERS written); empty when empty() and no fence is wanted. Valid until the next change.
  ArrayView<const uint32_t> finish(bool fence_wanted);
  // finish(), then SUBMIT_3D on `ring` of context `ctx` (-1: the global timeline), then a new buffer. Returns the submission's fence (0:
  // nothing submitted; *status says whether that is an error, *device_status what the device layer said).
  uint64_t flush(VgpuContexts& contexts, uint32_t ctx, int32_t ring, bool fence_wanted, VgpuVirglStatus* status,
                 VgpuStatus* device_status = nullptr);
  // Drops what was encoded and starts the buffer again (its storage stays this buffer's).
  void discard();

  // The validator: walks `words` command by command (section 11 host rules 1-3: opcode below MAX_COMMANDS, length within the buffer, the
  // documented payload shape).
  static VgpuVirglCheck check(ArrayView<const uint32_t> words);

 private:
  struct Buffer {
    driver::DmaBuffer memory;
    uint64_t fence = 0;   // of the submission that still reads it, 0 when free
  };
  // The buffer's dwords. The DMA block is 4096-byte aligned and lives as long as the Buffer, so a uint32_t view over it is aligned and
  // valid; the stream is in native byte order (section 11).
  static ArrayView<uint32_t> words_of(const driver::DmaBuffer& memory);
  ArrayView<uint32_t> words() const { return words_of(buffers_[current_].memory); }
  // Checks the opcode's capability and length shape, room in the buffer, writes the header; the payload view to fill (empty on failure).
  ArrayView<uint32_t> open(uint32_t opcode, uint32_t object, uint32_t length, VgpuVirglStatus* status);
  VgpuVirglStatus single(uint32_t opcode, uint32_t value);
  VgpuVirglStatus check_stage(uint32_t stage) const;
  bool capable(uint32_t opcode) const;
  // Starts buffer `index`: SET_SUB_CTX at the start of the normal part.
  void start(uint32_t index);
  // Moves to the other buffer, waiting for its submission if it is still in flight.
  VgpuVirglStatus next(VgpuContexts& contexts);

  allocators::IAllocator& allocator_;
  const VgpuVirglCaps& caps_;
  uint32_t sub_ctx_;
  Buffer buffers_[kBuffers];
  uint32_t current_ = 0;
  bool ready_ = false;
  uint32_t base_ = 0;        // first dword of the normal part (1024 with the transfer area, else 0)
  uint32_t used_ = 0;        // dwords of the normal part, SET_SUB_CTX included
  uint32_t transfer_dwords_ = 0;
  uint32_t transfers_ = 0;
  uint32_t finished_ = 0;    // dwords of the laid-out buffer while finished
};

}  // namespace hardware::virtio_gpu
