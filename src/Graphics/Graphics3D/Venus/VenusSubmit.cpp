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

// The Venus device's command buffer and submit: each ICommandBuffer call is written at once into the Vulkan command buffer of the recording's slot (no
// list of commands, no second pass, no thread of its own), with VirglDevice's refusals and semantics (nothing survives a submit; a
// pass resets the pipeline; textures, buffers, constants and topology carry over between passes), then submitted and waited for. Every pass, dispatch and
// storing draw is fenced off by a full memory barrier, which is what GL gives virgl implicitly.
#include <new>
#include "GpuScheduler/GpuThread.hpp"
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Graphics/Graphics3D/Venus/VenusObjects.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/ByteStream.hpp"

namespace graphics {

VkDescriptorPool VenusDevice::descriptor_pool_current() { return pools_.count() ? pools_[pools_.count() - 1] : nullptr; }

namespace {

VkFormat texel_vk_format(TexelFormat f) {
  switch (f) {
    case TexelFormat::R32G32B32A32Float: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case TexelFormat::R32G32B32A32Uint: return VK_FORMAT_R32G32B32A32_UINT;
    case TexelFormat::R32G32B32A32Sint: return VK_FORMAT_R32G32B32A32_SINT;
    case TexelFormat::R32G32B32Float: return VK_FORMAT_R32G32B32_SFLOAT;
    case TexelFormat::R32G32B32Uint: return VK_FORMAT_R32G32B32_UINT;
    case TexelFormat::R32G32B32Sint: return VK_FORMAT_R32G32B32_SINT;
    case TexelFormat::R16G16B16A16Float: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case TexelFormat::R16G16B16A16Unorm: return VK_FORMAT_R16G16B16A16_UNORM;
    case TexelFormat::R16G16B16A16Uint: return VK_FORMAT_R16G16B16A16_UINT;
    case TexelFormat::R16G16B16A16Snorm: return VK_FORMAT_R16G16B16A16_SNORM;
    case TexelFormat::R16G16B16A16Sint: return VK_FORMAT_R16G16B16A16_SINT;
    case TexelFormat::R32G32Float: return VK_FORMAT_R32G32_SFLOAT;
    case TexelFormat::R32G32Uint: return VK_FORMAT_R32G32_UINT;
    case TexelFormat::R32G32Sint: return VK_FORMAT_R32G32_SINT;
    case TexelFormat::R10G10B10A2Unorm: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case TexelFormat::R10G10B10A2Uint: return VK_FORMAT_A2B10G10R10_UINT_PACK32;
    case TexelFormat::R11G11B10Float: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case TexelFormat::R8G8B8A8Unorm: return VK_FORMAT_R8G8B8A8_UNORM;
    case TexelFormat::R8G8B8A8Uint: return VK_FORMAT_R8G8B8A8_UINT;
    case TexelFormat::R8G8B8A8Snorm: return VK_FORMAT_R8G8B8A8_SNORM;
    case TexelFormat::R8G8B8A8Sint: return VK_FORMAT_R8G8B8A8_SINT;
    case TexelFormat::R16G16Float: return VK_FORMAT_R16G16_SFLOAT;
    case TexelFormat::R16G16Unorm: return VK_FORMAT_R16G16_UNORM;
    case TexelFormat::R16G16Uint: return VK_FORMAT_R16G16_UINT;
    case TexelFormat::R16G16Snorm: return VK_FORMAT_R16G16_SNORM;
    case TexelFormat::R16G16Sint: return VK_FORMAT_R16G16_SINT;
    case TexelFormat::R32Float: return VK_FORMAT_R32_SFLOAT;
    case TexelFormat::R32Uint: return VK_FORMAT_R32_UINT;
    case TexelFormat::R32Sint: return VK_FORMAT_R32_SINT;
    case TexelFormat::R8G8Unorm: return VK_FORMAT_R8G8_UNORM;
    case TexelFormat::R8G8Uint: return VK_FORMAT_R8G8_UINT;
    case TexelFormat::R8G8Snorm: return VK_FORMAT_R8G8_SNORM;
    case TexelFormat::R8G8Sint: return VK_FORMAT_R8G8_SINT;
    case TexelFormat::R16Float: return VK_FORMAT_R16_SFLOAT;
    case TexelFormat::R16Unorm: return VK_FORMAT_R16_UNORM;
    case TexelFormat::R16Uint: return VK_FORMAT_R16_UINT;
    case TexelFormat::R16Snorm: return VK_FORMAT_R16_SNORM;
    case TexelFormat::R16Sint: return VK_FORMAT_R16_SINT;
    case TexelFormat::R8Unorm: return VK_FORMAT_R8_UNORM;
    case TexelFormat::R8Uint: return VK_FORMAT_R8_UINT;
    case TexelFormat::R8Snorm: return VK_FORMAT_R8_SNORM;
    case TexelFormat::R8Sint: return VK_FORMAT_R8_SINT;
    default: return VK_FORMAT_UNDEFINED;
  }
}

tgsi::ValueType value_of(Format f) {
  if (!is_integer_format(f)) return tgsi::ValueType::Float;
  return is_signed_integer_format(f) ? tgsi::ValueType::Sint : tgsi::ValueType::Uint;
}

tgsi::ValueType value_of(TexelFormat f) {
  const TexelKind k = texel_layout(f).kind;
  return k == TexelKind::Uint ? tgsi::ValueType::Uint : k == TexelKind::Sint ? tgsi::ValueType::Sint : tgsi::ValueType::Float;
}

// The TGSI image format a storage image is accessed as (the format the shader's image type names).
tgsi::ImageFormat tgsi_format(Format f) {
  using I = tgsi::ImageFormat;
  switch (f) {
    case Format::B8G8R8A8Unorm: case Format::R8G8B8A8Unorm: return I::R8G8B8A8Unorm;   // (8-bit storage images are kept RGBA)
    case Format::R16G16B16A16Float: return I::R16G16B16A16Float;
    case Format::R32G32B32A32Float: return I::R32G32B32A32Float;
    case Format::R16G16B16A16Unorm: return I::R16G16B16A16Unorm;
    case Format::R32G32B32A32Uint: return I::R32G32B32A32Uint;
    case Format::R32G32B32A32Sint: return I::R32G32B32A32Sint;
    case Format::R16G16B16A16Uint: return I::R16G16B16A16Uint;
    case Format::R16G16B16A16Sint: return I::R16G16B16A16Sint;
    case Format::R8G8B8A8Uint: return I::R8G8B8A8Uint;
    case Format::R16G16B16A16Snorm: return I::R16G16B16A16Snorm;
    case Format::R10G10B10A2Unorm: return I::R10G10B10A2Unorm;
    case Format::R32Uint: return I::R32Uint;
    case Format::R32Sint: return I::R32Sint;
    case Format::R32Float: return I::R32Float;
    case Format::R8Unorm: return I::R8Unorm;
    case Format::R8G8Unorm: return I::R8G8Unorm;
    case Format::R8Snorm: return I::R8Snorm;
    case Format::R8Uint: return I::R8Uint;
    case Format::R8Sint: return I::R8Sint;
    case Format::R8G8Snorm: return I::R8G8Snorm;
    case Format::R8G8Uint: return I::R8G8Uint;
    case Format::R8G8Sint: return I::R8G8Sint;
    case Format::R8G8B8A8Snorm: return I::R8G8B8A8Snorm;
    case Format::R8G8B8A8Sint: return I::R8G8B8A8Sint;
    case Format::R16Unorm: return I::R16Unorm;
    case Format::R16Snorm: return I::R16Snorm;
    case Format::R16Uint: return I::R16Uint;
    case Format::R16Sint: return I::R16Sint;
    case Format::R16Float: return I::R16Float;
    case Format::R16G16Unorm: return I::R16G16Unorm;
    case Format::R16G16Snorm: return I::R16G16Snorm;
    case Format::R16G16Uint: return I::R16G16Uint;
    case Format::R16G16Sint: return I::R16G16Sint;
    case Format::R16G16Float: return I::R16G16Float;
    case Format::R32G32Uint: return I::R32G32Uint;
    case Format::R32G32Sint: return I::R32G32Sint;
    case Format::R32G32Float: return I::R32G32Float;
    case Format::R11G11B10Float: return I::R11G11B10Float;
    case Format::R10G10B10A2Uint: return I::R10G10B10A2Uint;
    default: return I::None;
  }
}

tgsi::ImageFormat tgsi_format(TexelFormat f) {
  using I = tgsi::ImageFormat;
  switch (f) {
    case TexelFormat::R32G32B32A32Float: return I::R32G32B32A32Float;
    case TexelFormat::R32G32B32A32Uint: return I::R32G32B32A32Uint;
    case TexelFormat::R32G32B32A32Sint: return I::R32G32B32A32Sint;
    case TexelFormat::R16G16B16A16Float: return I::R16G16B16A16Float;
    case TexelFormat::R16G16B16A16Unorm: return I::R16G16B16A16Unorm;
    case TexelFormat::R16G16B16A16Uint: return I::R16G16B16A16Uint;
    case TexelFormat::R16G16B16A16Snorm: return I::R16G16B16A16Snorm;
    case TexelFormat::R16G16B16A16Sint: return I::R16G16B16A16Sint;
    case TexelFormat::R32G32Float: return I::R32G32Float;
    case TexelFormat::R32G32Uint: return I::R32G32Uint;
    case TexelFormat::R32G32Sint: return I::R32G32Sint;
    case TexelFormat::R10G10B10A2Unorm: return I::R10G10B10A2Unorm;
    case TexelFormat::R10G10B10A2Uint: return I::R10G10B10A2Uint;
    case TexelFormat::R11G11B10Float: return I::R11G11B10Float;
    case TexelFormat::R8G8B8A8Unorm: return I::R8G8B8A8Unorm;
    case TexelFormat::R8G8B8A8Uint: return I::R8G8B8A8Uint;
    case TexelFormat::R8G8B8A8Snorm: return I::R8G8B8A8Snorm;
    case TexelFormat::R8G8B8A8Sint: return I::R8G8B8A8Sint;
    case TexelFormat::R16G16Float: return I::R16G16Float;
    case TexelFormat::R16G16Unorm: return I::R16G16Unorm;
    case TexelFormat::R16G16Uint: return I::R16G16Uint;
    case TexelFormat::R16G16Snorm: return I::R16G16Snorm;
    case TexelFormat::R16G16Sint: return I::R16G16Sint;
    case TexelFormat::R32Float: return I::R32Float;
    case TexelFormat::R32Uint: return I::R32Uint;
    case TexelFormat::R32Sint: return I::R32Sint;
    case TexelFormat::R8G8Unorm: return I::R8G8Unorm;
    case TexelFormat::R8G8Uint: return I::R8G8Uint;
    case TexelFormat::R8G8Snorm: return I::R8G8Snorm;
    case TexelFormat::R8G8Sint: return I::R8G8Sint;
    case TexelFormat::R16Float: return I::R16Float;
    case TexelFormat::R16Unorm: return I::R16Unorm;
    case TexelFormat::R16Uint: return I::R16Uint;
    case TexelFormat::R16Snorm: return I::R16Snorm;
    case TexelFormat::R16Sint: return I::R16Sint;
    case TexelFormat::R8Unorm: return I::R8Unorm;
    case TexelFormat::R8Uint: return I::R8Uint;
    case TexelFormat::R8Snorm: return I::R8Snorm;
    case TexelFormat::R8Sint: return I::R8Sint;
    default: return I::None;
  }
}

struct BoundTexture {
  VenusImage* image = nullptr;
  SamplerDesc sampler;
  bool has_view = false;
  TextureView view;
  // (the host's view and sampler of the binding, looked up by the first draw that uses it and kept while it stays bound: both live as long as the image and
  // the device do)
  VkImageView vk_view = nullptr;
  VkSampler vk_sampler = nullptr;
};
struct BoundStorage {
  VenusBuffer* buffer = nullptr;
  uint64_t offset = 0, size = 0;
};
struct BoundImage {
  VenusImage* image = nullptr;
  StorageImageView view;
};
struct BoundTexel {
  VenusBuffer* buffer = nullptr;
  TexelBufferView view;
};

// Queries. Vulkan, like GL, counts one query of a kind at a time: each query of ours is the sum of the segments of its kind's pool that ran while it was open.
// A segment ends and the next begins whenever a query of its kind begins or ends, a rendering begins or ends, or the command buffer is split; a timestamp is
// written where its query ends.
enum QueryCategory : uint32_t { kQueryCatOcclusion, kQueryCatStatistics, kQueryCatStream0, kQueryCategories = kQueryCatStream0 + kMaxGeometryStreams };
struct RecordedQuery {
  bool begun = false, ended = false;
  QueryKind kind = QueryKind::Occlusion;
  uint32_t stream = 0;
  uint32_t timestamp = 0;
  uint64_t synthetic = 0;
};
struct QuerySegment {
  uint32_t category = 0, index = 0;
  bool no_fragment = false;   // (a statistics segment around a draw whose pixel shader stands in for none: its fragment shader runs are not counted)
  uint64_t open[kMaxOcclusionQueries / 64] = {};
};

}  // namespace

class VenusCommands;
// The queries of a submit left running, counted when the device has waited for it (VenusDevice::finish_readback_locked).
struct VenusQueryReadback {
  explicit VenusQueryReadback(allocators::IAllocator& allocator) : segments(allocator) {}
  VenusCommands* commands = nullptr;   // (whose counts these are; nullptr: none waiting)
  uint32_t used[VenusDevice::kPoolKinds] = {};
  bool copied = false;                 // (the submit copied its results into its slot's memory: VenusDevice::query_results)
  RecordedQuery queries[kMaxOcclusionQueries];
  List<QuerySegment> segments;
};

// Where a submit gave up (IGraphicsDevice::last_submit_failure): the line of this file of the first refusal of the last submit that failed, 0 none. One number
// for the device: the caller that was refused asks at once.
static uint32_t g_submit_failure_line = 0;
static uint64_t g_work_counts[VenusWorkCounts::kCount] = {};
VenusWorkCounts venus_work_counts() {
  VenusWorkCounts c;
  for (uint32_t i = 0; i < VenusWorkCounts::kCount; ++i) c.counts[i] = __atomic_load_n(&g_work_counts[i], __ATOMIC_RELAXED);
  return c;
}
void venus_count(uint32_t which, uint64_t n) { __atomic_fetch_add(&g_work_counts[which], n, __ATOMIC_RELAXED); }
#define VENUS_SUBMIT_FAILED fail(__LINE__)

namespace {

// What a recording is in the middle of: the pass, the bindings, what its Vulkan command buffer was last told, its queries and stream output. Everything here is
// as a recording begins when the structure is made anew (VenusCommands::reset).
struct VenusEncoding {
  VenusEncoding() {
    for (int32_t& c : current_) c = -1;
  }
  VenusSlot* slot_ = nullptr;      // (the recording's slot, from its first command: VenusCommands::open)
  VkCommandBuffer cb_ = nullptr;   // (the slot's)
  bool begun_ = false;             // (cb_ is being recorded into)
  bool consumed_ = false;          // (submitted: nothing more is recorded or submitted until begin())
  bool ok_ = true;                 // (what end() says: no command was refused for its arguments alone)
  uint32_t failure_ = 0;           // (the line of the first command the device refused; the commands after it are dropped and the submit fails)
  // the pass
  bool in_pass_ = false, rendering_ = false;
  RenderPassBegin pass_;
  VenusImage* targets_[kMaxColorTargets] = {};
  uint32_t target_count_ = 0;
  VenusImage* depth_ = nullptr;
  Extent2D extent_;
  uint32_t layers_ = 1;
  uint32_t samples_ = 1;
  // bindings
  VenusPipeline* pipeline_ = nullptr;          // graphics
  VenusPipeline* compute_ = nullptr;
  VkPipeline bound_pipeline_ = nullptr;
  // What the command buffer was last told, so that a draw sends only what differs from the draw before it (a scene's draws mostly repeat the viewport, the
  // stencil reference, the vertex buffers and often every binding of the descriptor set). Forgotten - forget_sent() - when the command buffer is begun anew,
  // or the recording drew something of its own into it.
  static constexpr uint32_t kMaxWrites = 1 + 2 * tgsi::kMaxUnits + tgsi::kMaxStages * (tgsi::kMaxBoundConstantBuffers + tgsi::kMaxTexelViews + tgsi::kMaxStorage + tgsi::kMaxImages);
  using SentWrite = VenusSetWrite;
  struct Sent {
    bool viewports = false;
    uint32_t viewport_count = 0;
    VkViewport vps[kMaxViewports];
    VkRect2D scs[kMaxViewports];
    bool stencil = false;
    uint32_t stencil_front = 0, stencil_back = 0;
    bool vertex[kMaxVertexBuffers] = {};
    VkBuffer vertex_buffer[kMaxVertexBuffers] = {};
    VkDeviceSize vertex_offset[kMaxVertexBuffers] = {};
    bool rate = false;
    VkExtent2D rate_size = {0, 0};
    VkFragmentShadingRateCombinerOpKHR rate_ops[2] = {};
    // the graphics descriptor set: the variant it is of, what was written into it, and how it is bound
    const VenusPipeline::Variant* set_variant = nullptr;
    VkDescriptorSet set = nullptr;
    uint32_t write_count = 0;
    SentWrite writes[kMaxWrites];
    VkDescriptorSet bound_set = nullptr;
    VkPipelineLayout bound_layout = nullptr;
    uint32_t bound_offset = 0;
  } sent_;
  // (the variant the last draw used: most draws use the pipeline and the binding shape of the draw before)
  VenusPipeline* last_variant_pipeline_ = nullptr;
  VenusVariantKey last_variant_key_;
  VenusPipeline::Variant* last_variant_ = nullptr;
  struct VertexBinding {
    VenusBuffer* buffer = nullptr;
    uint64_t offset = 0;
  } vertex_[kMaxVertexBuffers];
  VenusBuffer* index_ = nullptr;
  IndexType index_type_ = IndexType::Uint16;
  uint64_t index_offset_ = 0;
  BoundTexture textures_[kMaxTextureUnits];
  BoundStorage storage_[kMaxStorageBuffers];
  BoundImage images_[kMaxStorageImages];
  BoundTexel texels_[kMaxImageSlots];
  ConstByteView constants_;        // (the constants pushed last: in the command buffer's own store)
  bool pushed_ = false;            // (constants were pushed since begin())
  bool constants_dirty_ = true;
  uint32_t constants_rows_ = 0;    // (the rows the current block has written: a pipeline that reads more needs a block of its own)
  uint32_t constants_at_ = 0;      // where the current block is in its chunk
  VenusMemory* ring_ = nullptr;    // the chunk of the slot's constant blocks being filled (VenusDevice::ring_chunk), its number and what is used of it
  uint32_t ring_index_ = 0;
  uint32_t ring_used_ = 0;
  uint32_t flushes_ = 0;
  PrimitiveTopology topology_ = PrimitiveTopology::TriangleList;
  uint32_t patch_points_ = 0;
  Viewport viewports_[kMaxViewports];
  Rect2D scissors_[kMaxViewports];
  uint32_t viewport_count_ = 1, scissor_count_ = 1;
  // the depth bounds test (kFeature2DepthBounds; dynamic state, set before a draw when it changed or the command buffer is new)
  bool depth_bounds_ = false, depth_bounds_dirty_ = true;
  float depth_min_ = 0, depth_max_ = 1;
  // the sample positions set (kFeature2SamplePositions; 0 pixels: the standard ones)
  uint32_t positions_samples_ = 0, positions_pixels_ = 0;
  SamplePosition positions_[kMaxSamplePositions];
  // view instancing (kFeature2ViewInstancing): the view of the draws that follow and what is added to their viewport and layer (the constants' system row)
  uint32_t view_id_ = 0, view_viewport_ = 0, view_layer_ = 0;
  // coarse shading (kFeature2ShadingRate): the rate, the combiners, the shading-rate image and whether the current rendering reads it
  uint32_t rate_ = 0;
  ShadingRateCombiner rate_primitive_ = ShadingRateCombiner::Passthrough, rate_image_combiner_ = ShadingRateCombiner::Passthrough;
  VenusImage* rate_image_ = nullptr;
  bool rate_attached_ = false;
  // (queries: see QueryCategory, UserQuery and QuerySegment)
  enum Category : uint32_t { kCatOcclusion = kQueryCatOcclusion, kCatStatistics = kQueryCatStatistics, kCatStream0 = kQueryCatStream0, kCategories = kQueryCategories };
  using UserQuery = RecordedQuery;
  using Segment = QuerySegment;
  UserQuery queries_[kMaxOcclusionQueries];
  uint64_t open_[kMaxOcclusionQueries / 64] = {};
  int32_t order_[kMaxOcclusionQueries];   // (the open queries in the order they began: end_occlusion_query ends the newest)
  uint32_t order_count_ = 0;
  int32_t current_[kCategories];
  uint32_t used_[VenusDevice::kPoolKinds] = {};
  uint32_t reset_from_[VenusDevice::kPoolKinds] = {};   // (the pools' queries below these were reset by a submit the recording made midway: flush_midway)
  bool any_queries_ = false;
  bool results_copied_ = false;   // (copy_query_results did: the counts are read from the slot's memory, not asked of the host)
  // Stream output. Each binding (a Fill) starts at its offset; each draw that writes it reads a counter slot and leaves where it got to in a new one, so that the start
  // of every draw is known afterwards. (A host that finds a primitive too big for the room left sets the counter to the binding's end - RADV does -, where Direct3D
  // keeps it after the last primitive written: the read-back works Direct3D's out from the draw's start and its primitives' size.)
  struct Target {
    VenusBuffer* buffer = nullptr;
    uint32_t counter = 0;                // (the slot with where the next draw starts)
    uint32_t fill = 0;
    uint64_t end = kStreamOutputNoEnd;   // (where the writes stop: the binding's end, or the buffer's)
  } so_[kMaxStreamOutputBuffers];
  struct Fill {
    VenusBuffer* buffer = nullptr;
    uint32_t start_slot = 0;
    uint64_t limit = 0;                  // (the binding's end within the buffer)
  };
  struct SoDraw {
    uint32_t fill = 0, read = 0, write = 0;
    uint32_t primitive_bytes = 0;        // (what one primitive of the draw takes in this buffer: 0 when not known)
  };
  static constexpr uint32_t kMaxFills = 256;   // (bindings of stream output buffers a submit makes)
  Fill fills_[kMaxFills];
  uint32_t fill_count_ = 0;
  uint32_t work_[VenusWorkCounts::kCount] = {};   // (venus_work_counts: added to the device's at the submit)
  uint32_t slots_used_ = 0;
  bool so_active_ = false;
  uint32_t so_used_ = 0;
  VkBuffer so_counter_buffers_[kMaxStreamOutputBuffers] = {};
  VkDeviceSize so_counter_offsets_[kMaxStreamOutputBuffers] = {};
};

}  // namespace

// The device's command buffer. Every command is turned into the host's at once: the bindings are kept as state (VenusEncoding), a draw writes its pipeline,
// descriptor set, dynamic state and draw call into the Vulkan command buffer of the recording's slot, and submit() has only that command buffer to end and
// hand to the queue (VenusDevice::finish_slot). Nothing is kept of the commands themselves, and nothing goes over them a second time.
//
// A command the device refuses (a draw without a pipeline, an image of the wrong use, a feature the host lacks) fails the submit, as it did when the commands
// were looked at only then: the first refusal's line is kept, the commands after it are dropped, and submit() runs what was recorded before it and says no
// (IGraphicsDevice::last_submit_failure has the line).
//
// One thread records into a command buffer at a time (ICommandBuffer's rule); other threads record into theirs meanwhile and call the device. What recordings
// share is locked where it is kept: the pipelines' variants and descriptor sets (VenusDevice::pipeline_lock), the images' views and the samplers
// (objects_lock), the device's memory window and the slots (the queue's lock, taken only for the moment a slot or memory is asked for).
class VenusCommands final : public ICommandBuffer, private VenusEncoding {
 public:
  VenusCommands(VenusDevice& device, allocators::IAllocator& allocator)
      : d_(device), vk_(device.vk()), views_(allocator), pipelines_(allocator), buffers_(allocator), segments_(allocator), so_draws_(allocator) {
    features2_ = device.info().features2;
    note_stamp_ = device.new_note_stamp();
  }

  // ---- ICommandBuffer ----
  void begin() override { reset_recording(); }
  void begin_render_pass(const RenderPassBegin& pass) override {
    if (live()) check(begin_pass(pass));
  }
  void end_render_pass() override {
    if (!live()) return;
    if (!in_pass_) (void)VENUS_SUBMIT_FAILED;
    else end_pass();
  }
  void bind_pipeline(const IPipeline* pipeline) override {
    if (!live()) return;
    VenusPipeline* p = const_cast<VenusPipeline*>(static_cast<const VenusPipeline*>(pipeline));   // (callers keep pipelines const; their variant caches are the device's)
    if (!p || p->compute()) (void)VENUS_SUBMIT_FAILED;
    else pipeline_ = p, bound_pipeline_ = nullptr, constants_dirty_ = true;
  }
  void bind_compute_pipeline(const IPipeline* pipeline) override {
    if (!live()) return;
    VenusPipeline* p = const_cast<VenusPipeline*>(static_cast<const VenusPipeline*>(pipeline));
    if (!p || !p->compute() || in_pass_) (void)VENUS_SUBMIT_FAILED;
    else compute_ = p, constants_dirty_ = true;
  }
  void bind_vertex_buffer(IBuffer* buffer, uint64_t offset) override { bind_vertex_buffer_slot(0, buffer, offset); }
  void bind_vertex_buffer_slot(uint32_t slot, IBuffer* buffer, uint64_t offset) override {
    if (!live()) return;
    if (slot >= kMaxVertexBuffers) {
      (void)VENUS_SUBMIT_FAILED;
      return;
    }
    vertex_[slot] = {static_cast<VenusBuffer*>(buffer), offset};
    note_buffer(vertex_[slot].buffer);
  }
  void bind_index_buffer(IBuffer* buffer, IndexType type, uint64_t offset) override {
    if (!live()) return;
    index_ = static_cast<VenusBuffer*>(buffer), index_type_ = type, index_offset_ = offset;
    note_buffer(index_);
  }
  void push_constants(const void* data, uint32_t size) override {
    if (!data || size > kMaxPushConstantBytes || size % 16 != 0) {
      ok_ = false;
      return;
    }
    if (!live()) return;
    // (the command buffer's own copy: the caller's bytes are its own again when this returns, and a draw's block is written from here - constants_offset)
    const ByteView store(constant_store_, size);
    (void)store.copy_from(ConstByteView(static_cast<const uint8_t*>(data), size));
    constants_ = store;
    pushed_ = true;
    constants_dirty_ = true;
  }
  ConstByteView pushed_constants() const override { return pushed_ ? constants_ : ConstByteView(); }
  void bind_texture(uint32_t unit, IImage* image, const SamplerDesc& sampler) override {
    if (unit >= kMaxTextureUnits || !image) {
      ok_ = false;
      return;
    }
    if (!live()) return;
    VenusImage* v = static_cast<VenusImage*>(image);
    if (!(v->desc().usage & kImageSampled)) {
      (void)VENUS_SUBMIT_FAILED;
      return;
    }
    BoundTexture& t = textures_[unit];
    t.image = v, t.sampler = sampler, t.has_view = false, t.view = TextureView();
    t.vk_view = nullptr, t.vk_sampler = nullptr;
    constants_dirty_ = true;   // (the comparison rows follow the samplers)
  }
  void bind_texture_view(uint32_t unit, IImage* image, const SamplerDesc& sampler, const TextureView& view) override {
    if (unit >= kMaxTextureUnits || !image) {
      ok_ = false;
      return;
    }
    if (!live()) return;
    VenusImage* v = static_cast<VenusImage*>(image);
    if (!(v->desc().usage & kImageSampled)) {
      (void)VENUS_SUBMIT_FAILED;
      return;
    }
    // (the counts made whole, as texture_view_fits wants them)
    TextureView whole = view;
    if (whole.level_count == 0) whole.level_count = v->mip_levels() > whole.base_level ? v->mip_levels() - whole.base_level : 0;
    if (whole.layer_count == 0) whole.layer_count = v->layer_count() > whole.first_layer ? v->layer_count() - whole.first_layer : 0;
    BoundTexture& t = textures_[unit];
    t.image = v, t.sampler = sampler, t.has_view = true, t.view = whole;
    t.vk_view = nullptr, t.vk_sampler = nullptr;
    constants_dirty_ = true;
    if (!texture_view_fits(v->desc().kind, v->desc().layers, v->mip_levels(), whole)) (void)VENUS_SUBMIT_FAILED;
  }
  void set_viewport(const Viewport& viewport) override {
    if (!live()) return;
    viewports_[0] = viewport, viewport_count_ = 1;
  }
  void set_scissor(const Rect2D& scissor) override {
    if (!live()) return;
    if (!in_pass_) (void)VENUS_SUBMIT_FAILED;
    else scissors_[0] = scissor, scissor_count_ = 1;
  }
  void set_viewports(ArrayView<const Viewport> viewports) override {
    const uint32_t count = static_cast<uint32_t>(viewports.size() < kMaxViewports ? viewports.size() : kMaxViewports);
    if (count == 0 || !live()) return;
    if (count > 1 && !d_.context().caps().multi_viewport) {
      (void)VENUS_SUBMIT_FAILED;
      return;
    }
    for (uint32_t i = 0; i < count; ++i) viewports_[i] = viewports[i];
    viewport_count_ = count;
  }
  void set_scissors(ArrayView<const Rect2D> scissors) override {
    const uint32_t count = static_cast<uint32_t>(scissors.size() < kMaxViewports ? scissors.size() : kMaxViewports);
    if (count == 0 || !live()) return;
    if (!in_pass_ || (count > 1 && !d_.context().caps().multi_viewport)) {
      (void)VENUS_SUBMIT_FAILED;
      return;
    }
    for (uint32_t i = 0; i < count; ++i) scissors_[i] = scissors[i];
    scissor_count_ = count;
  }
  void draw(uint32_t vertex_count, uint32_t first_vertex, uint32_t instance_count, uint32_t first_instance) override {
    if (live()) check(draw_now(false, vertex_count, first_vertex, 0, instance_count, first_instance));
  }
  void draw_indexed(uint32_t index_count, uint32_t first_index, int32_t vertex_offset, uint32_t instance_count, uint32_t first_instance) override {
    if (live()) check(draw_now(true, index_count, first_index, vertex_offset, instance_count, first_instance));
  }
  void set_depth_bounds(bool enable, float min, float max) override {
    if (!live()) return;
    if (!d_.context().caps().depth_bounds) {
      (void)VENUS_SUBMIT_FAILED;
      return;
    }
    depth_bounds_ = enable, depth_min_ = min, depth_max_ = max;
    depth_bounds_dirty_ = true;
  }
  void set_sample_positions(uint32_t samples, uint32_t pixels, ArrayView<const SamplePosition> positions) override {
    if (pixels != 0 && (uint64_t{samples} * pixels > kMaxSamplePositions || positions.size() < uint64_t{samples} * pixels)) {
      ok_ = false;
      return;
    }
    if (live()) check(set_sample_positions_now(samples, pixels, positions));
  }
  // (each of the three below only where the device offers its feature: the kernel sends none otherwise, and a stray one fails the submit)
  void set_view_instance(uint32_t view_id, uint32_t viewport_offset, uint32_t layer_offset) override {
    if (!live()) return;
    if (!(features2_ & kFeature2ViewInstancing)) {
      (void)VENUS_SUBMIT_FAILED;
      return;
    }
    view_id_ = view_id, view_viewport_ = viewport_offset, view_layer_ = layer_offset;
    constants_dirty_ = true;
  }
  void set_shading_rate(uint32_t rate, ShadingRateCombiner primitive, ShadingRateCombiner image) override {
    if (!live()) return;
    if (!(features2_ & kFeature2ShadingRate) || static_cast<uint32_t>(primitive) > static_cast<uint32_t>(ShadingRateCombiner::Sum) ||
        static_cast<uint32_t>(image) > static_cast<uint32_t>(ShadingRateCombiner::Sum)) {
      (void)VENUS_SUBMIT_FAILED;
      return;
    }
    rate_ = rate, rate_primitive_ = primitive, rate_image_combiner_ = image;
  }
  void set_shading_rate_image(IImage* image) override {
    if (live()) check(set_shading_rate_image_now(static_cast<VenusImage*>(image)));
  }
  void set_patch_control_points(uint32_t count) override {
    if (!live()) return;
    if (count == 0 || count > kMaxPatchControlPoints) (void)VENUS_SUBMIT_FAILED;
    else patch_points_ = count;
  }
  void set_primitive_topology(PrimitiveTopology topology) override {
    if (live()) topology_ = topology;
  }
  void resolve_image(IImage* destination, IImage* source, ResolveMode mode) override { resolve_layer(destination, source, 0, mode); }
  void resolve_layer(IImage* destination, IImage* source, uint32_t source_layer, ResolveMode mode) override {
    if (live()) check(resolve_now(static_cast<VenusImage*>(destination), static_cast<VenusImage*>(source), mode, source_layer));
  }
  void copy_samples(IImage* destination, IImage* source, const Rect2D& region, uint32_t x, uint32_t y) override {
    if (live()) check(copy_samples_now(static_cast<VenusImage*>(destination), static_cast<VenusImage*>(source), region, x, y));
  }
  void copy_image(IImage* destination, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, IImage* source, uint32_t source_level, uint32_t source_layer, const Rect2D& region) override {
    if (!destination || !source || level > 0xFFFF || source_level > 0xFFFF) {
      ok_ = false;
      return;
    }
    if (live()) check(copy_image_now(static_cast<VenusImage*>(destination), level, layer, x, y, static_cast<VenusImage*>(source), source_level, source_layer, region));
  }
  void bind_stream_output(uint32_t slot, IBuffer* buffer, uint64_t offset, uint64_t end = kStreamOutputNoEnd) override {
    if (slot >= kMaxStreamOutputBuffers) {
      ok_ = false;
      return;
    }
    if (!live()) return;
    note_buffer(static_cast<VenusBuffer*>(buffer));
    check(bind_stream_output_now(slot, static_cast<VenusBuffer*>(buffer), offset, end));
  }
  void bind_storage_buffer(uint32_t slot, IBuffer* buffer, uint64_t offset, uint64_t size) override {
    if (slot >= kMaxStorageBuffers) {
      ok_ = false;
      return;
    }
    if (!live()) return;
    if (!buffer) {
      // (an unbound bound constant buffer: its descriptor reads zeros; another storage slot may not be unbound)
      if (!constant_buffer_slot_of(slot)) {
        (void)VENUS_SUBMIT_FAILED;
        return;
      }
      storage_[slot] = {nullptr, 0, 0};
      return;
    }
    storage_[slot] = {static_cast<VenusBuffer*>(buffer), offset, size > 0xFFFFFFFFu ? 0xFFFFFFFFu : size};
    note_buffer(storage_[slot].buffer);
  }
  void bind_constant_buffer(ShaderStage stage, uint32_t slot, IBuffer* buffer, uint64_t offset, uint64_t size) override {
    if (static_cast<uint32_t>(stage) >= kShaderStageCount || slot >= kMaxBoundConstantBuffers || offset % kConstantBufferOffsetAlignment || size % 16 || size > kMaxBoundConstantBytes ||
        (!buffer && (offset || size))) {
      ok_ = false;
      return;
    }
    if (!live()) return;
    bind_storage_buffer(constant_buffer_slot(stage, slot), buffer, offset, size);
  }
  void bind_storage_image(uint32_t slot, IImage* image, const StorageImageView& view) override {
    if (slot >= kMaxStorageImages) {
      ok_ = false;
      return;
    }
    if (!live()) return;
    VenusImage* v = static_cast<VenusImage*>(image);
    if (v && (!(v->desc().usage & kImageStorage) || view.level >= v->mip_levels() || view.layer_count == 0 || view.first_layer >= v->level_layers(view.level) ||
              view.layer_count > v->level_layers(view.level) - view.first_layer || !storage_view_compatible(v->format(), view.format))) {
      (void)VENUS_SUBMIT_FAILED;
      return;
    }
    images_[slot] = {v, view};
    texels_[slot] = BoundTexel();   // (the u# slot holds an image or a typed buffer view, not both)
  }
  void bind_storage_texel_buffer(uint32_t slot, IBuffer* buffer, const TexelBufferView& view) override {
    if (slot >= kMaxImageSlots) {
      ok_ = false;
      return;
    }
    if (!live()) return;
    VenusBuffer* b = static_cast<VenusBuffer*>(buffer);
    if (b) {
      const uint32_t bytes = texel_bytes(view.format);
      if (!texel_format_valid(view.format) || texel_vk_format(view.format) == VK_FORMAT_UNDEFINED || view.elements == 0 || bytes == 0 || view.offset % bytes != 0 ||
          view.offset > b->size() || uint64_t{view.elements} * bytes > b->size() - view.offset) {
        (void)VENUS_SUBMIT_FAILED;
        return;
      }
    }
    texels_[slot] = {b, view};
    if (slot < kMaxStorageImages) images_[slot] = BoundImage();
    note_buffer(b);
  }
  void dispatch(uint32_t groups_x, uint32_t groups_y, uint32_t groups_z) override {
    if (live()) check(dispatch_now(groups_x, groups_y, groups_z));
  }
  void begin_occlusion_query(uint32_t slot) override { begin_query(slot, QueryKind::Occlusion); }
  void begin_query(uint32_t slot, QueryKind kind, uint32_t stream = 0) override {
    if (slot >= kMaxOcclusionQueries) {
      ok_ = false;
      return;
    }
    if (live()) check(begin_query_now(slot, kind, stream & 3));
  }
  void end_occlusion_query() override {
    if (live()) check(end_query_now(false, 0));   // (the most recent query still open)
  }
  void end_query(uint32_t slot) override {
    if (slot >= kMaxOcclusionQueries) {
      ok_ = false;
      return;
    }
    if (live()) check(end_query_now(true, slot));
  }
  bool occlusion_result(uint32_t slot, uint64_t* samples) const override { return query_value(slot, 0, samples); }
  // The counts of a submit the device left running come when it has been waited for: asking for one waits.
  bool query_value(uint32_t slot, uint32_t index, uint64_t* value) const override {
    await_results();
    if (slot >= kMaxOcclusionQueries || index >= kMaxQueryValues || !result_done_[slot]) return false;
    *value = results_[slot][index];
    return true;
  }
  void defer_completion(bool defer) override { defer_completion_ = defer; }
  bool query_results_ready() const override { return !results_pending(); }
  bool end() override { return ok_; }

  // ---- for the device ----
  // Ends the recording's command buffer and gives it to the queue (VenusDevice::submit_start). False: a command was refused, or the host refused the submit.
  [[nodiscard]] bool submit_recording();
  // The number of its submit when that was left running for a caller that waits for it (VenusDevice::submit_finish), taken: 0 when there is nothing to wait for.
  uint64_t take_awaited_serial() {
    const uint64_t serial = awaited_serial_;
    awaited_serial_ = 0;
    return serial;
  }
  // Whose work the recording was when it was submitted (the GPU scheduler's client of the thread that submitted it).
  uint64_t client() const { return client_; }
  // As begin(): nothing recorded (a recording not submitted is given up) and no results, once the counts of a submit left running have come.
  void reset_recording() {
    await_results();
    give_up();
    reset();
  }
  bool results_pending() const { return __atomic_load_n(&results_pending_, __ATOMIC_ACQUIRE); }
  void set_results_pending(bool pending) { __atomic_store_n(&results_pending_, pending, __ATOMIC_RELEASE); }   // (the device's, under the queue's lock, or the recording's own before its submit)
  // For the device, when a submit has run: all the values of the query of `slot` (at most kMaxQueryValues; the rest 0).
  void set_query_values(uint32_t slot, ArrayView<const uint64_t> values) {
    if (slot >= kMaxOcclusionQueries) return;
    for (uint32_t i = 0; i < kMaxQueryValues; ++i) results_[slot][i] = i < values.size() ? values[i] : 0;
    result_done_[slot] = true;
  }

 private:
  // The first refusal's line is the recording's (VENUS_SUBMIT_FAILED); always false.
  bool fail(uint32_t line) {
    if (!failure_) failure_ = line;
    return false;
  }
  // (a step that said no without a line of its own)
  void check(bool done) {
    if (!done) [[unlikely]] (void)VENUS_SUBMIT_FAILED;
  }
  // Whether the command is recorded: not after a refusal, not after submit() without a begin(); the first command takes the recording's slot.
  bool live() {
    if (failure_ != 0 || consumed_) [[unlikely]] return consumed_ ? VENUS_SUBMIT_FAILED : false;
    return cb_ != nullptr || open();
  }
  bool open() {
    slot_ = d_.acquire_slot();
    if (!slot_) [[unlikely]] return VENUS_SUBMIT_FAILED;
    cb_ = slot_->cb;
    begun_ = true;
    return true;
  }
  void await_results() const {
    if (results_pending()) d_.settle();
  }
  // What was recorded and not submitted is dropped, and the slot is free again.
  void give_up() {
    if (!slot_) return;
    release();
    d_.release_slot(*slot_);
    slot_ = nullptr, cb_ = nullptr;
  }
  void reset() {
    VenusEncoding* state = this;
    new (state) VenusEncoding();   // (plain data: made anew in place)
    pipelines_.clear(), buffers_.clear(), segments_.clear(), so_draws_.clear();
    note_stamp_ = d_.new_note_stamp();
    for (bool& done : result_done_) done = false;
  }
  // The buffers the recording uses, each once (but for one another recording noted in between, which is kept twice): mark_buffers.
  void note_buffer(VenusBuffer* b) {
    if (!b || b->noted_by() == note_stamp_) return;
    if (buffers_.push_back(b)) b->set_noted_by(note_stamp_);
    else (void)VENUS_SUBMIT_FAILED;   // (its memory would not wait for the submit)
  }
  void mark_buffers(uint64_t serial);
  void release();
  [[nodiscard]] bool retire();

  bool begin_pass(const RenderPassBegin& p);
  void end_pass();
  bool resume_rendering();
  void barrier();
  bool draw_now(bool indexed, uint32_t count, uint32_t first, int32_t vertex_offset, uint32_t instance_count, uint32_t first_instance);
  bool dispatch_now(uint32_t groups_x, uint32_t groups_y, uint32_t groups_z);
  bool bind_resources(VenusPipeline& p, VenusPipeline::Variant& v, VkPipelineBindPoint point);
  bool key_for(VenusPipeline& p, VenusVariantKey* key);
  uint32_t constants_offset(bool* ok, uint32_t rows);
  VkBufferView buffer_view(VenusBuffer* b, uint64_t offset, uint64_t range, VkFormat format);
  bool flush_midway();
  void set_viewports();
  void note_pipeline(VenusPipeline* p);
  // queries
  bool begin_query_now(uint32_t slot, QueryKind kind, uint32_t stream);
  bool end_query_now(bool named, uint32_t unit);
  void segments_close();
  void segments_open();
  void segment_close(uint32_t category);
  void segment_open(uint32_t category, bool no_fragment);
  void set_depth_bounds_state();
  bool copy_samples_now(VenusImage* dst, VenusImage* src, const Rect2D& r, uint32_t x, uint32_t y);
  bool copy_image_now(VenusImage* dst, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, VenusImage* src, uint32_t source_level, uint32_t source_layer, const Rect2D& r);
  // sample positions, view instancing, coarse shading
  bool set_sample_positions_now(uint32_t samples, uint32_t pixels, ArrayView<const SamplePosition> positions);
  bool custom_locations() const;
  bool positions_set() const;
  bool centre_pass() const;
  void set_sample_locations();
  bool set_shading_rate_image_now(VenusImage* image);
  bool prepare_rate_attachment();
  VkRenderingFragmentShadingRateAttachmentInfoKHR rate_info() {
    VkRenderingFragmentShadingRateAttachmentInfoKHR r = vk_struct<VkRenderingFragmentShadingRateAttachmentInfoKHR>(VK_STRUCTURE_TYPE_RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_INFO_KHR);
    const VenusDevice::RateAttachment* a = rate_attached_ ? d_.rate_attachment() : nullptr;
    r.imageView = a ? a->view : nullptr;
    r.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    r.shadingRateAttachmentTexelSize = {d_.context().caps().shading_rate_texel, d_.context().caps().shading_rate_texel};
    return r;
  }
  void set_fragment_shading_rate();
  bool read_queries();
  [[nodiscard]] bool defer_counts();
  void copy_query_results();
  bool resolve_now(VenusImage* dst, VenusImage* src, ResolveMode mode, uint32_t layer);
  // stream output
  bool bind_stream_output_now(uint32_t unit, VenusBuffer* b, uint64_t offset, uint64_t end);
  bool begin_stream_output(VenusPipeline& p);
  void end_stream_output();
  void stream_output_results();
  bool new_slot(uint32_t* slot) {
    if (slots_used_ >= VenusDevice::kStreamOutputCounters) [[unlikely]] return VENUS_SUBMIT_FAILED;
    *slot = slots_used_++;
    return true;
  }
  void forget_sent() {
    sent_.viewports = sent_.stencil = sent_.rate = false;
    for (bool& v : sent_.vertex) v = false;
    sent_.set_variant = nullptr, sent_.set = nullptr, sent_.bound_set = nullptr;
  }
  void set_stencil_reference(uint32_t front, uint32_t back) {
    if (sent_.stencil && sent_.stencil_front == front && sent_.stencil_back == back) return;
    if (front == back) {
      vk_.CmdSetStencilReference(cb_, VK_STENCIL_FACE_FRONT_AND_BACK, front);
    } else {
      vk_.CmdSetStencilReference(cb_, VK_STENCIL_FACE_FRONT_BIT, front);
      vk_.CmdSetStencilReference(cb_, VK_STENCIL_FACE_BACK_BIT, back);
    }
    sent_.stencil = true, sent_.stencil_front = front, sent_.stencil_back = back;
  }

  VenusDevice& d_;
  const TcosKernelVulkan& vk_;
  uint32_t features2_ = 0;   // (the device's DeviceInfo::features2: the commands of features it does not offer fail the submit)
  bool defer_completion_ = false;
  bool results_pending_ = false;   // (atomic: its submit was left running and its queries are still to be counted)
  uint64_t awaited_serial_ = 0;
  uint64_t client_ = 0;
  // what the recording made, and what it uses
  struct MadeView {
    VkBufferView view;
  };
  List<MadeView> views_;
  List<VenusPipeline*> pipelines_;   // (their descriptor sets are given back after the submit)
  List<VenusBuffer*> buffers_;       // (marked with the submit's number: mark_buffers)
  uint64_t note_stamp_ = 0;          // (what a pipeline in pipelines_ and a buffer in buffers_ is marked with)
  List<Segment> segments_;
  List<SoDraw> so_draws_;
  // the queries' counts, from the recording's submit until the next begin()
  uint64_t results_[kMaxOcclusionQueries][kMaxQueryValues] = {};
  bool result_done_[kMaxOcclusionQueries] = {};
  uint8_t constant_store_[kMaxPushConstantBytes];   // (the constants pushed last: VenusEncoding::constants_)
};

uint32_t category_of(QueryKind k, uint32_t stream) {
  switch (k) {
    case QueryKind::Occlusion: case QueryKind::OcclusionPredicate: return 0;
    case QueryKind::SoPrimitivesWritten: case QueryKind::SoPrimitivesNeeded: return 2 + stream;
    case QueryKind::Timestamp: case QueryKind::TimestampFrequency: case QueryKind::TimestampDisjoint: return ~0u;
    default: return 1;
  }
}

void VenusCommands::barrier() {
  VkMemoryBarrier2 mb = vk_struct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
  mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT;
  mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_WRITE_BIT;
  mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
  VkDependencyInfo di = vk_struct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  di.memoryBarrierCount = 1, di.pMemoryBarriers = &mb;
  vk_.CmdPipelineBarrier2(cb_, &di);
}

void VenusCommands::note_pipeline(VenusPipeline* p) {
  if (p->noted_by() == note_stamp_) return;   // (every draw comes here: not a search of the list)
  for (VenusPipeline* q : pipelines_)
    if (q == p) return;   // (another recording noted it in between)
  if (pipelines_.push_back(p)) p->set_noted_by(note_stamp_);
  else (void)VENUS_SUBMIT_FAILED;   // (its sets would never be given back)
}

VkBufferView VenusCommands::buffer_view(VenusBuffer* b, uint64_t offset, uint64_t range, VkFormat format) {
  VkBufferViewCreateInfo ci = vk_struct<VkBufferViewCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO);
  ci.buffer = b->buffer(), ci.format = format, ci.offset = offset, ci.range = range;
  VkBufferView v = nullptr;
  if (vk_.CreateBufferView(d_.device(), &ci, nullptr, &v) != VK_SUCCESS) return nullptr;
  if (!views_.push_back({v})) [[unlikely]] {
    vk_.DestroyBufferView(d_.device(), v, nullptr);
    return nullptr;
  }
  return v;
}

// What the recording made for itself, once the GPU is done with it (or it was never submitted).
void VenusCommands::release() {
  for (const MadeView& v : views_) vk_.DestroyBufferView(d_.device(), v.view, nullptr);
  views_.clear();
  for (VenusPipeline* p : pipelines_) p->reset_sets(slot_->index);
}

// release() for a submit left running: handed to the slot, which lets go of the same once the device has waited for it. False without memory for the slot's
// lists: nothing is handed over, and the submit is waited for.
bool VenusCommands::retire() {
  bool all = true;
  for (const MadeView& v : views_) all = all && d_.retire_view(*slot_, v.view);
  for (VenusPipeline* p : pipelines_) all = all && d_.retire_sets(*slot_, p);
  if (!all) [[unlikely]] {
    d_.drop_retired(*slot_);
    return false;
  }
  views_.clear();
  pipelines_.clear();
  return true;
}

// The pass's attachments, cleared or kept (VirglDevice's refusals: at least one colour or depth target, depth is D32F, the extents agree; gaps are null attachments).
bool VenusCommands::begin_pass(const RenderPassBegin& p) {
  if (in_pass_) return VENUS_SUBMIT_FAILED;
  const uint32_t declared = p.color_target_count > 0 && p.color_target_count <= kMaxColorTargets ? p.color_target_count : 1;
  for (VenusImage*& t : targets_) t = nullptr;
  targets_[0] = static_cast<VenusImage*>(p.color);
  for (uint32_t i = 0; i + 1 < declared; ++i) targets_[i + 1] = static_cast<VenusImage*>(p.extra_colors[i]);
  // (trailing gaps are not targets: a pass is as long as its last colour image)
  uint32_t count = declared;
  while (count > 1 && !targets_[count - 1]) --count;
  target_count_ = count;
  VenusImage* depth = static_cast<VenusImage*>(p.depth);
  if (depth && (depth->format() != Format::D32Float || !(depth->desc().usage & kImageDepthAttachment))) return VENUS_SUBMIT_FAILED;
  // (a leading gap takes the pass's size and sample count from the first colour target present, or the depth image)
  VenusImage* first_color = nullptr;
  uint32_t first_index = 0;
  for (uint32_t t = 0; t < target_count_; ++t)
    if (targets_[t]) {
      first_color = targets_[t];
      first_index = t;
      break;
    }
  if (!first_color && !depth) return VENUS_SUBMIT_FAILED;
  Extent2D e;
  uint32_t samples = 1;
  if (first_color) {
    if (p.level[first_index] >= first_color->mip_levels()) return VENUS_SUBMIT_FAILED;
    e = {mip_extent(first_color->extent().width, p.level[first_index]), mip_extent(first_color->extent().height, p.level[first_index])};
    samples = first_color->desc().samples;
  } else {
    if (p.level[kMaxColorTargets] >= depth->mip_levels()) return VENUS_SUBMIT_FAILED;
    e = {mip_extent(depth->extent().width, p.level[kMaxColorTargets]), mip_extent(depth->extent().height, p.level[kMaxColorTargets])};
    samples = depth->desc().samples;
  }
  for (uint32_t t = 0; t < target_count_; ++t) {
    VenusImage* x = targets_[t];
    if (!x) continue;      // (a gap)
    if (!(x->desc().usage & kImageColorAttachment) || x->format() == Format::D32Float || x == depth) return VENUS_SUBMIT_FAILED;
    for (uint32_t j = 0; j < t; ++j)
      if (targets_[j] == x) return VENUS_SUBMIT_FAILED;
    if (p.level[t] >= x->mip_levels() || mip_extent(x->extent().width, p.level[t]) != e.width || mip_extent(x->extent().height, p.level[t]) != e.height || x->desc().samples != samples)
      return VENUS_SUBMIT_FAILED;
  }
  if (depth && (p.level[kMaxColorTargets] >= depth->mip_levels() || mip_extent(depth->extent().width, p.level[kMaxColorTargets]) < e.width ||
                mip_extent(depth->extent().height, p.level[kMaxColorTargets]) < e.height || depth->desc().samples != samples))
    return VENUS_SUBMIT_FAILED;      // (a larger depth target: its top left part, the render area)
  for (uint32_t t = 0; t <= kMaxColorTargets; ++t) {
    VenusImage* img = t == kMaxColorTargets ? depth : t < target_count_ ? targets_[t] : nullptr;
    if (!img) continue;
    const uint32_t have = img->level_layers(p.level[t]);
    if (p.layer_count[t] == 0 || p.first_layer[t] >= have || p.layer_count[t] > have - p.first_layer[t]) return VENUS_SUBMIT_FAILED;
    if (!img->target_view(p.level[t], p.first_layer[t], p.layer_count[t])) return VENUS_SUBMIT_FAILED;
  }
  pass_ = p;
  depth_ = depth;
  extent_ = e;
  samples_ = samples;
  layers_ = p.layer_count[0];
  for (uint32_t t = 1; t < target_count_; ++t)
    if (targets_[t] && p.layer_count[t] > layers_) layers_ = p.layer_count[t];
  if (depth && p.layer_count[kMaxColorTargets] > layers_) layers_ = p.layer_count[kMaxColorTargets];
  in_pass_ = true;
  constants_dirty_ = true;   // (the pass's samples are in the constant block)
  pipeline_ = nullptr;   // (every pass binds its pipeline, as on virgl)
  bound_pipeline_ = nullptr;
  viewports_[0] = {0, 0, static_cast<float>(e.width), static_cast<float>(e.height), 0, 1};
  scissors_[0] = {0, 0, e.width, e.height};
  viewport_count_ = scissor_count_ = 1;
  barrier();
  // the first rendering clears what the pass clears; resume_rendering keeps everything
  VkRenderingAttachmentInfo colors[kMaxColorTargets];
  for (uint32_t t = 0; t < target_count_; ++t) {
    colors[t] = vk_struct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    if (!targets_[t]) {
      colors[t].imageView = VK_NULL_HANDLE;      // (a gap: the position stays, the attachment is unused)
      continue;
    }
    colors[t].imageView = targets_[t]->target_view(p.level[t], p.first_layer[t], p.layer_count[t]);
    colors[t].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    colors[t].loadOp = p.clear_color ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    colors[t].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    const Vec4 c = p.clear_color_value;
    const Format f = targets_[t]->format();
    if (is_integer_format(f)) {   // (an integer target's clear colour is the integers' bits in the floats, as integer values travel everywhere in this interface)
      const float in[4] = {c.x, c.y, c.z, c.w};
      __builtin_memcpy(colors[t].clearValue.color.uint32, in, sizeof in);
    } else {
      colors[t].clearValue.color.float32[0] = c.x, colors[t].clearValue.color.float32[1] = c.y;
      colors[t].clearValue.color.float32[2] = c.z, colors[t].clearValue.color.float32[3] = c.w;
    }
  }
  VkRenderingAttachmentInfo dz = vk_struct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
  VkRenderingAttachmentInfo st = vk_struct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
  if (depth) {
    dz.imageView = depth->target_view(p.level[kMaxColorTargets], p.first_layer[kMaxColorTargets], p.layer_count[kMaxColorTargets]);
    dz.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    dz.loadOp = p.clear_depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    dz.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    dz.clearValue.depthStencil = {p.clear_depth_value, p.clear_stencil_value};
    st = dz;
    st.loadOp = p.clear_stencil ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
  }
  VkRenderingInfo ri = vk_struct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
  ri.renderArea = {{0, 0}, {e.width, e.height}};
  ri.layerCount = layers_;
  ri.colorAttachmentCount = target_count_, ri.pColorAttachments = colors;
  ri.pDepthAttachment = depth ? &dz : nullptr;
  ri.pStencilAttachment = depth && depth->desc().stencil ? &st : nullptr;
  segments_close();
  if (!prepare_rate_attachment()) return VENUS_SUBMIT_FAILED;
  VkRenderingFragmentShadingRateAttachmentInfoKHR rate = rate_info();
  if (rate_attached_) ri.pNext = &rate;
  vk_.CmdBeginRendering(cb_, &ri);
  rendering_ = true;
  segments_open();
  return true;
}

// The pass's rendering again, keeping what the attachments hold (after a barrier inside the pass, or a flush).
bool VenusCommands::resume_rendering() {
  VkRenderingAttachmentInfo colors[kMaxColorTargets];
  for (uint32_t t = 0; t < target_count_; ++t) {
    colors[t] = vk_struct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    if (!targets_[t]) {
      colors[t].imageView = VK_NULL_HANDLE;
      continue;
    }
    colors[t].imageView = targets_[t]->target_view(pass_.level[t], pass_.first_layer[t], pass_.layer_count[t]);
    colors[t].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    colors[t].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, colors[t].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  }
  VkRenderingAttachmentInfo dz = vk_struct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
  if (depth_) {
    dz.imageView = depth_->target_view(pass_.level[kMaxColorTargets], pass_.first_layer[kMaxColorTargets], pass_.layer_count[kMaxColorTargets]);
    dz.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    dz.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, dz.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  }
  VkRenderingInfo ri = vk_struct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
  ri.renderArea = {{0, 0}, {extent_.width, extent_.height}};
  ri.layerCount = layers_;
  ri.colorAttachmentCount = target_count_, ri.pColorAttachments = colors;
  ri.pDepthAttachment = depth_ ? &dz : nullptr;
  ri.pStencilAttachment = depth_ && depth_->desc().stencil ? &dz : nullptr;
  segments_close();
  if (!prepare_rate_attachment()) return VENUS_SUBMIT_FAILED;
  VkRenderingFragmentShadingRateAttachmentInfoKHR rate = rate_info();
  if (rate_attached_) ri.pNext = &rate;
  vk_.CmdBeginRendering(cb_, &ri);
  rendering_ = true;
  segments_open();
  bound_pipeline_ = nullptr;   // (bindings are re-made at the next draw)
  return true;
}

void VenusCommands::end_pass() {
  end_stream_output();
  segments_close();
  if (rendering_) vk_.CmdEndRendering(cb_);
  segments_open();
  rendering_ = false;
  in_pass_ = false;
  pipeline_ = nullptr;
  bound_pipeline_ = nullptr;
  barrier();
}

// The constant block of the next draw or dispatch, in this submit's ring (the push constants, zero up to row 256, then the bound samplers' comparisons, the pass's samples per pixel -
// kRasterizerRegister - and the system row, kVenusSystemRow).
// A block of the ring for the next draw or dispatch: its constants and the device's rows. Only the rows the pipeline's stages declare (`rows`, ~0u all of them) are
// written - the constants, then zeros up to there - and the device's rows: what no stage reads is left as it was (writing the whole block, most of it unread
// zeros, was the most of the device's own work for a draw).
uint32_t VenusCommands::constants_offset(bool* ok, uint32_t rows) {
  *ok = true;
  if (!constants_dirty_ && rows <= constants_rows_) return constants_at_;
  constexpr uint32_t kBlock = kVenusConstantRows * 16;
  const uint32_t align = d_.uniform_alignment();
  uint32_t at = (ring_used_ + align - 1) / align * align;
  if (!ring_) ring_ = d_.ring_chunk(*slot_, ring_index_);
  if (!ring_ || uint64_t{at} + kBlock > ring_->size) {
    // (the slot's next chunk; without one the caller runs what there is and asks again, from the first chunk)
    VenusMemory* next = ring_ ? d_.ring_chunk(*slot_, ring_index_ + 1) : nullptr;
    if (!next) {
      *ok = false;
      return 0;
    }
    ring_ = next, ++ring_index_;
    at = 0;
  }
  ByteView block(ring_->map + at, kBlock);
  const uint64_t program_bytes = uint64_t{rows < kSamplerCompareRegister ? rows : kSamplerCompareRegister} * 16;
  const uint64_t copied = constants_.size() < program_bytes ? constants_.size() : program_bytes;
  if (copied) (void)block.first(copied).copy_from(constants_.first(copied));
  if (program_bytes > copied) block.subview(copied, program_bytes - copied).fill(0);
  constants_rows_ = rows;
  for (uint32_t u = 0; u < kMaxTextureUnits; ++u) {
    float row[4];
    sampler_compare_constant(textures_[u].image ? textures_[u].sampler.compare : CompareOp::Never, textures_[u].image && textures_[u].sampler.filter == Filter::Linear, row);
    (void)block.subview(uint64_t{kSamplerCompareRegister + u} * 16, 16).copy_from(ConstByteView(reinterpret_cast<const uint8_t*>(row), 16));   // (four floats' bytes)
  }
  const uint32_t samples = in_pass_ ? samples_ : 1u;
  // (and which samples are at the pixel's centre, for GetSamplePosition: bit u the texture of unit u, bit kRasterizerCentreBit the pass's - images made with
  // ImageDesc::centre_samples, the pass's unless positions were set for its count)
  uint32_t centred = centre_pass() && !positions_set() ? 1u << kRasterizerCentreBit : 0u;
  for (uint32_t u = 0; u < kMaxTextureUnits; ++u) centred |= uint32_t{textures_[u].image && textures_[u].image->desc().centre_samples} << u;
  // (z and w: the bound pipeline's least and greatest point size - at least 1, as PointState::clamp -, which a text that writes a point size clamps it to)
  const PointState* points = pipeline_ ? &pipeline_->desc().points : nullptr;
  const float least = points && points->min_size > 1.0f ? points->min_size : 1.0f, most = points && points->max_size > 1.0f ? points->max_size : 1.0f;
  const uint32_t raster_row[4] = {samples, centred, __builtin_bit_cast(uint32_t, least), __builtin_bit_cast(uint32_t, most)};
  (void)block.subview(uint64_t{kRasterizerRegister} * 16, 16).copy_from(ConstByteView(reinterpret_cast<const uint8_t*>(raster_row), 16));   // (an unsigned integer's bits)
  // (the system row: the view of view instancing - SV_ViewID - and what is added to the primitives' viewport and layer, as 32-bit unsigned numbers)
  ByteWriter system(block.subview(uint64_t{kVenusSystemRow} * 16, 16));
  system.le32(view_id_), system.le32(view_viewport_), system.le32(view_layer_), system.le32(0);
  constants_at_ = at;
  ring_used_ = at + kBlock;
  ++work_[VenusWorkCounts::kConstantBlocks];
  constants_dirty_ = false;
  return at;
}

// What the bound textures and storage make of the pipeline's variant.
bool VenusCommands::key_for(VenusPipeline& p, VenusVariantKey* key) {
  *key = VenusVariantKey();
  for (uint32_t u = 0; u < kMaxTextureUnits; ++u)
    if (textures_[u].image) {
      const bool stencil = textures_[u].sampler.stencil && textures_[u].image->desc().stencil;
      key->unit_type[u] = static_cast<uint8_t>(stencil ? tgsi::ValueType::Uint : value_of(textures_[u].image->format()));
      if (textures_[u].sampler.unnormalized) key->unnormalized |= 1u << u;   // (the shaders divide the coordinates by the size)
    }
  const VenusShaderModule* modules[tgsi::kMaxStages] = {};
  const uint32_t n = p.stage_modules(modules);
  for (uint32_t s = 0; s < n; ++s) {
    const TgsiBindings& tb = modules[s]->desc().tgsi_bindings;
    for (uint32_t k = 0; k < tb.texel_count && k < tgsi::kMaxTexelViews; ++k) {
      const uint32_t slot = tb.texels[k];
      if (slot < kMaxImageSlots && texels_[slot].buffer) key->texel_type[s][k] = static_cast<uint8_t>(value_of(texels_[slot].view.format));
    }
    for (uint32_t k = 0; k < tb.image_count && k < tgsi::kMaxImages; ++k) {
      const uint32_t slot = tb.images[k];
      tgsi::ImageFormat f = tgsi::ImageFormat::None;
      if (slot < kMaxStorageImages && images_[slot].image) {
        const Format view = images_[slot].view.format != Format::Undefined ? images_[slot].view.format : images_[slot].image->format();
        f = tgsi_format(view);
      } else if (slot < kMaxImageSlots && texels_[slot].buffer) {
        f = tgsi_format(texels_[slot].view.format);
      }
      key->image_format[s][k] = static_cast<uint8_t>(f);
    }
  }
  if (!p.compute()) {
    for (uint32_t t = 0; t < target_count_; ++t) key->color_format[t] = targets_[t] ? targets_[t]->vk_format() : VK_FORMAT_UNDEFINED;
    key->depth_format = depth_ ? depth_->vk_format() : 0;
    key->samples = samples_;
    key->topology = static_cast<uint32_t>(topology_);
    key->patch_points = topology_ == PrimitiveTopology::PatchList ? patch_points_ : 0;
    if (custom_locations()) key->flags |= kVariantSampleLocations;
    if (view_viewport_ || view_layer_) key->flags |= kVariantViewOffsets;
  }
  return true;
}

// The variant's descriptor set, written with what is bound, and bound at the pipeline's point.
bool VenusCommands::bind_resources(VenusPipeline& p, VenusPipeline::Variant& v, VkPipelineBindPoint point) {
  bool room = false;
  const uint32_t rows = p.constant_rows();
  uint32_t offset = constants_offset(&room, rows);
  if (!room) {
    if (!flush_midway()) return VENUS_SUBMIT_FAILED;
    offset = constants_offset(&room, rows);
    if (!room) return VENUS_SUBMIT_FAILED;
  }
  // (the set is chosen once what goes into it is known: the same bindings as the draw before go on with its set)
  VkDescriptorSet set = nullptr;
  note_pipeline(&p);
  VkWriteDescriptorSet writes[kMaxWrites];
  VkDescriptorImageInfo image_infos[kMaxWrites];
  VkDescriptorBufferInfo buffer_infos[kMaxWrites];
  VkBufferView texel_views[kMaxWrites];
  uint32_t n = 0;
  auto write = [&](uint32_t binding, VkDescriptorType type) -> VkWriteDescriptorSet& {
    VkWriteDescriptorSet& w = writes[n];
    w = vk_struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    w.dstSet = set, w.dstBinding = binding, w.descriptorCount = 1, w.descriptorType = type;
    w.pImageInfo = &image_infos[n], w.pBufferInfo = &buffer_infos[n], w.pTexelBufferView = &texel_views[n];
    image_infos[n] = {}, buffer_infos[n] = {}, texel_views[n] = nullptr;
    ++n;
    return w;
  };
  const bool null_ok = d_.context().caps().null_descriptor;
  {
    write(tgsi::kBindingConstants, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC);
    buffer_infos[n - 1] = {ring_->buffer, 0, kVenusConstantRows * 16};
  }
  // texture units: draws bind units 0 .. texture_count - 1 and every one must be bound; a dispatch the units up to the highest bound (the others null)
  for (uint32_t u = 0; u < tgsi::kMaxUnits; ++u) {
    const bool wants = (v.unit_mask >> u & 1) || (v.sampler_mask >> u & 1);
    if (!wants) continue;
    BoundTexture& t = textures_[u];
    if (!t.image) {
      if (!p.compute() || !null_ok) return VENUS_SUBMIT_FAILED;
      if (v.unit_mask >> u & 1) write(tgsi::kBindingTexture + u, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
      if (v.sampler_mask >> u & 1) {
        write(tgsi::kBindingSampler + u, VK_DESCRIPTOR_TYPE_SAMPLER);
        image_infos[n - 1].sampler = d_.sampler_for(SamplerDesc(), false);
      }
      continue;
    }
    // (a view of levels and layers the pass draws into is refused; other levels or layers of a target may be read, as on virgl)
    if (in_pass_ && !p.compute()) {
      const ImageDesc& id = t.image->desc();
      const uint32_t first_level = t.has_view ? t.view.base_level : 0, levels = t.has_view ? t.view.level_count : id.mip_levels;
      const uint32_t first_layer = t.has_view ? t.view.first_layer : 0, layers = t.has_view ? t.view.layer_count : t.image->layer_count();
      auto drawn_into = [&](uint32_t level, uint32_t first, uint32_t count) {
        if (level < first_level || level >= first_level + levels) return false;
        if (id.kind == TextureKind::Texture3D) return true;   // (a volume's slices are one subresource of its level)
        return first < first_layer + layers && first_layer < first + count;
      };
      for (uint32_t k = 0; k < target_count_; ++k)
        if (targets_[k] == t.image && drawn_into(pass_.level[k], pass_.first_layer[k], pass_.layer_count[k])) return VENUS_SUBMIT_FAILED;
      if (depth_ == t.image && drawn_into(pass_.level[kMaxColorTargets], pass_.first_layer[kMaxColorTargets], pass_.layer_count[kMaxColorTargets])) return VENUS_SUBMIT_FAILED;
    }
    const bool stencil = t.sampler.stencil && t.image->desc().stencil;
    if (!t.vk_view) t.vk_view = t.has_view ? t.image->sampled_view(t.view, stencil) : t.image->whole_view(stencil);
    if (!t.vk_view) return VENUS_SUBMIT_FAILED;
    if (v.unit_mask >> u & 1) {
      write(tgsi::kBindingTexture + u, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
      image_infos[n - 1].imageView = t.vk_view, image_infos[n - 1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    }
    if (v.sampler_mask >> u & 1) {
      if (!t.vk_sampler) t.vk_sampler = d_.sampler_for(t.sampler, stencil || is_integer_format(t.image->format()));
      if (!t.vk_sampler) return VENUS_SUBMIT_FAILED;
      write(tgsi::kBindingSampler + u, VK_DESCRIPTOR_TYPE_SAMPLER);
      image_infos[n - 1].sampler = t.vk_sampler;
    }
  }
  // each stage's storage, through its module's numbering
  for (uint32_t s = 0; s < v.stage_count; ++s) {
    const TgsiBindings& tb = v.stage_module[s]->desc().tgsi_bindings;
    for (uint32_t cbn = 0; cbn < tgsi::kMaxBoundConstantBuffers; ++cbn) {
      if (!(v.constant_buffer_mask[s] >> cbn & 1)) continue;
      write(tgsi::binding_bound_constant(s, cbn), VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
      const uint32_t slot = tb.constant_buffer_base + cbn;
      if (!constant_buffer_slot_of(slot)) [[unlikely]] return VENUS_SUBMIT_FAILED;
      const uint32_t rows = tb.constant_rows[cbn];
      if (!rows || rows > tgsi::kMaxConstantRows) [[unlikely]] return VENUS_SUBMIT_FAILED;
      const BoundStorage& c = storage_[slot];
      if (c.buffer && c.size) {
        buffer_infos[n - 1] = {c.buffer->buffer(), c.offset, c.size};
      } else {
        // (nothing bound: a buffer of zeros of the declared size)
        const VkBuffer zero = d_.zero_constant_buffer();
        if (!zero) [[unlikely]] return VENUS_SUBMIT_FAILED;
        buffer_infos[n - 1] = {zero, 0, uint64_t{rows} * 16};
      }
    }
    for (uint32_t k = 0; k < tgsi::kMaxTexelViews; ++k) {
      if (!(v.texel_mask[s] >> k & 1)) continue;
      write(tgsi::binding_texel(s, k), VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER);
      const uint32_t slot = k < tb.texel_count ? tb.texels[k] : kMaxImageSlots;
      if (slot < kMaxImageSlots && texels_[slot].buffer) {
        const BoundTexel& t = texels_[slot];
        texel_views[n - 1] = buffer_view(t.buffer, t.view.offset, uint64_t{t.view.elements} * texel_bytes(t.view.format), texel_vk_format(t.view.format));
        if (!texel_views[n - 1]) return VENUS_SUBMIT_FAILED;
      } else if (!null_ok) {
        return VENUS_SUBMIT_FAILED;
      }
    }
    for (uint32_t k = 0; k < tgsi::kMaxStorage; ++k) {
      if (!(v.storage_mask[s] >> k & 1)) continue;
      write(tgsi::binding_storage(s, k), VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
      const uint32_t slot = k < tb.storage_count ? tb.storage[k] : kMaxStorageBuffers;
      if (slot < kMaxStorageBuffers && storage_[slot].buffer && storage_[slot].size) {
        buffer_infos[n - 1] = {storage_[slot].buffer->buffer(), storage_[slot].offset, storage_[slot].size};
      } else if (!null_ok) {
        return VENUS_SUBMIT_FAILED;
      } else {
        buffer_infos[n - 1] = {nullptr, 0, VK_WHOLE_SIZE};   // (an unbound slot reads 0 and drops writes)
      }
    }
    for (uint32_t k = 0; k < tgsi::kMaxImages; ++k) {
      if (!(v.image_mask[s] >> k & 1)) continue;
      const bool buffer = (v.image_buffer_mask[s] >> k & 1) != 0;
      write(tgsi::binding_image(s, k), buffer ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
      const uint32_t slot = k < tb.image_count ? tb.images[k] : kMaxImageSlots;
      if (buffer) {
        if (slot < kMaxImageSlots && texels_[slot].buffer) {
          const BoundTexel& t = texels_[slot];
          texel_views[n - 1] = buffer_view(t.buffer, t.view.offset, uint64_t{t.view.elements} * texel_bytes(t.view.format), texel_vk_format(t.view.format));
          if (!texel_views[n - 1]) return VENUS_SUBMIT_FAILED;
        } else if (!null_ok) {
          return VENUS_SUBMIT_FAILED;
        }
      } else if (slot < kMaxStorageImages && images_[slot].image) {
        BoundImage& b = images_[slot];
        const Format vf = b.view.format != Format::Undefined ? b.view.format : b.image->format();
        bool swap = false;
        VkImageView view = b.image->storage_view(b.view.level, b.view.first_layer, b.view.layer_count, d_.vk_format(vf, true, &swap));
        if (!view) return VENUS_SUBMIT_FAILED;
        image_infos[n - 1].imageView = view, image_infos[n - 1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      } else if (!null_ok) {
        return VENUS_SUBMIT_FAILED;
      }
    }
  }
  // The same variant with the same bindings as the last draw: its set has them already. (Draws only: a dispatch has its own binding point and is rare.)
  const bool graphics = point == VK_PIPELINE_BIND_POINT_GRAPHICS;
  SentWrite content[kMaxWrites];
  // (what a set may be found by later: views and samplers, which live as long as their images and the device, and the constants' ring. A buffer view is
  // this recording's, and a storage buffer may be destroyed while the set that names it is kept: such a set is written for this draw only)
  bool keep = true;
  for (uint32_t i = 0; i < n; ++i) {
    content[i] = {writes[i].dstBinding, writes[i].descriptorType, image_infos[i].sampler, image_infos[i].imageView, buffer_infos[i].buffer, buffer_infos[i].offset, buffer_infos[i].range, texel_views[i]};
    keep = keep & (texel_views[i] == nullptr) & (buffer_infos[i].buffer == nullptr || writes[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC);
  }
  bool same = graphics && sent_.set_variant == &v && sent_.set && sent_.write_count == n;
  for (uint32_t i = 0; same && i < n; ++i) same = content[i] == sent_.writes[i];
  if (same) {
    set = sent_.set;
  } else {
    bool reused = false;
    set = p.set_for(v, slot_->index, ArrayView<VkWriteDescriptorSet>(writes, n), ArrayView<const SentWrite>(content, n), keep, &reused);
    if (!set) {
      // (a set this submit has not used is free again after a flush - which starts another command buffer: the caller binds everything again)
      if (!flush_midway()) return VENUS_SUBMIT_FAILED;
      return bind_resources(p, v, point);
    }
    if (reused) ++work_[VenusWorkCounts::kSetsReused];
    else ++work_[VenusWorkCounts::kSetsWritten], work_[VenusWorkCounts::kDescriptorsWritten] += n;
    if (graphics) {
      sent_.set_variant = &v, sent_.set = set, sent_.write_count = n;
      for (uint32_t i = 0; i < n; ++i) sent_.writes[i] = content[i];
    }
  }
  if (graphics && sent_.bound_set == set && sent_.bound_layout == v.layout && sent_.bound_offset == offset) return true;
  vk_.CmdBindDescriptorSets(cb_, point, v.layout, 0, 1, &set, 1, &offset);
  ++work_[VenusWorkCounts::kSetsBound];
  if (graphics) sent_.bound_set = set, sent_.bound_layout = v.layout, sent_.bound_offset = offset;
  return true;
}

void VenusCommands::set_viewports() {
  const uint32_t count = d_.context().caps().multi_viewport ? kMaxViewports : 1;
  VkViewport vps[kMaxViewports];
  VkRect2D scs[kMaxViewports];
  for (uint32_t i = 0; i < count; ++i) {
    // (the viewports and scissors past those set repeat the first, as on virgl; the scissors are clamped to the pass)
    const Viewport& v = viewports_[i < viewport_count_ ? i : 0];
    vps[i] = {v.x, v.y, v.width > 0 ? v.width : 1e-3f, v.height > 0 ? v.height : 1e-3f, v.min_depth, v.max_depth};
    if (!(v.width > 0) || !(v.height > 0)) vps[i].width = vps[i].height = 1e-3f;
    const Rect2D& r = scissors_[i < scissor_count_ && i < viewport_count_ ? i : 0];
    int64_t x0 = r.x, y0 = r.y, x1 = int64_t{r.x} + r.width, y1 = int64_t{r.y} + r.height;
    x0 = x0 < 0 ? 0 : x0, y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > extent_.width ? extent_.width : x1, y1 = y1 > extent_.height ? extent_.height : y1;
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    scs[i] = {{static_cast<int32_t>(x0), static_cast<int32_t>(y0)}, {static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)}};
  }
  if (sent_.viewports && sent_.viewport_count == count && __builtin_memcmp(sent_.vps, vps, sizeof(VkViewport) * count) == 0 &&
      __builtin_memcmp(sent_.scs, scs, sizeof(VkRect2D) * count) == 0)
    return;
  vk_.CmdSetViewport(cb_, 0, count, vps);
  vk_.CmdSetScissor(cb_, 0, count, scs);
  sent_.viewports = true, sent_.viewport_count = count;
  for (uint32_t i = 0; i < count; ++i) sent_.vps[i] = vps[i], sent_.scs[i] = scs[i];
}

bool VenusCommands::draw_now(bool indexed, uint32_t count, uint32_t first, int32_t vertex_offset, uint32_t instance_count, uint32_t first_instance) {
  if (!in_pass_ || !pipeline_) return VENUS_SUBMIT_FAILED;
  VenusPipeline& p = *pipeline_;
  const GraphicsPipelineDesc& desc = p.desc();
  if (desc.color_target_count > target_count_) return VENUS_SUBMIT_FAILED;
  if (indexed && !index_) return VENUS_SUBMIT_FAILED;
  for (uint32_t u = 0; u < desc.texture_count; ++u)
    if (!textures_[u].image) return VENUS_SUBMIT_FAILED;
  VenusVariantKey key;
  if (!key_for(p, &key)) return VENUS_SUBMIT_FAILED;
  VenusPipeline::Variant* v = &p == last_variant_pipeline_ && key == last_variant_key_ ? last_variant_ : p.variant(key);
  if (!v) return VENUS_SUBMIT_FAILED;
  last_variant_pipeline_ = &p, last_variant_key_ = key, last_variant_ = v;
  const uint32_t stencil_front = desc.stencil.enable ? desc.stencil.reference : 0;
  const uint32_t stencil_back = !desc.stencil.enable ? 0 : desc.separate_back_stencil ? desc.back_stencil.reference : desc.stencil.reference;
  if (bound_pipeline_ != v->pipeline) {
    vk_.CmdBindPipeline(cb_, VK_PIPELINE_BIND_POINT_GRAPHICS, v->pipeline);
    bound_pipeline_ = v->pipeline;
  }
  set_viewports();
  set_stencil_reference(stencil_front, stencil_back);
  const uint32_t flushes = flushes_;
  if (!bind_resources(p, *v, VK_PIPELINE_BIND_POINT_GRAPHICS)) return VENUS_SUBMIT_FAILED;
  if (flushes != flushes_ && !bind_resources(p, *v, VK_PIPELINE_BIND_POINT_GRAPHICS)) return VENUS_SUBMIT_FAILED;   // (a flush started a new command buffer: everything bound again)
  if (bound_pipeline_ != v->pipeline) {   // (the new command buffer has nothing of what was sent: forget_sent)
    vk_.CmdBindPipeline(cb_, VK_PIPELINE_BIND_POINT_GRAPHICS, v->pipeline);
    bound_pipeline_ = v->pipeline;
    set_viewports();
    set_stencil_reference(stencil_front, stencil_back);
  }
  for (uint32_t b = 0; b < p.binding_count(); ++b) {
    const VertexBinding& vb = vertex_[p.binding_slot(b)];
    if (!vb.buffer && !d_.context().caps().null_descriptor) return VENUS_SUBMIT_FAILED;   // (no buffer: the null descriptor, kFeature3NullVertexBuffers)
    const VkBuffer buffer = vb.buffer ? vb.buffer->buffer() : VK_NULL_HANDLE;
    const VkDeviceSize offset = vb.buffer ? vb.offset & 0xFFFFFFFFu : 0;
    if (b < kMaxVertexBuffers && sent_.vertex[b] && sent_.vertex_buffer[b] == buffer && sent_.vertex_offset[b] == offset) continue;
    vk_.CmdBindVertexBuffers(cb_, b, 1, &buffer, &offset);
    if (b < kMaxVertexBuffers) sent_.vertex[b] = true, sent_.vertex_buffer[b] = buffer, sent_.vertex_offset[b] = offset;
  }
  if (depth_bounds_dirty_) set_depth_bounds_state();
  if (key.flags & kVariantSampleLocations) set_sample_locations();
  set_fragment_shading_rate();
  if (desc.stream_output_count && !begin_stream_output(p)) return VENUS_SUBMIT_FAILED;
  // (a fragment shader that stands in for no pixel shader: Vulkan counts its runs, Direct3D none - the draw gets a statistics segment of its own whose PsInvocations
  // are left out)
  const bool stand_in = desc.stand_in_fragment && current_[kCatStatistics] >= 0;
  if (stand_in) segment_close(kCatStatistics), segment_open(kCatStatistics, true);
  ++work_[VenusWorkCounts::kDraws];
  if (indexed) {
    vk_.CmdBindIndexBuffer(cb_, index_->buffer(), index_offset_, index_type_ == IndexType::Uint32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
    vk_.CmdDrawIndexed(cb_, count, instance_count, first, vertex_offset, first_instance);
  } else {
    vk_.CmdDraw(cb_, count, instance_count, first, first_instance);
  }
  if (stand_in) segment_close(kCatStatistics), segment_open(kCatStatistics, false);
  end_stream_output();
  // (what a storing draw wrote is there for the next draw: the rendering is ended for a barrier and resumed)
  if (desc.fragment_stores || desc.vertex_stores || desc.geometry_stores || desc.tessellation_stores) {
    segments_close();
    vk_.CmdEndRendering(cb_);
    rendering_ = false;
    barrier();
    resume_rendering();
  }
  return true;
}

bool VenusCommands::dispatch_now(uint32_t groups_x, uint32_t groups_y, uint32_t groups_z) {
  if (in_pass_ || !compute_) return VENUS_SUBMIT_FAILED;
  VenusVariantKey key;
  if (!key_for(*compute_, &key)) return VENUS_SUBMIT_FAILED;
  VenusPipeline::Variant* v = compute_->variant(key);
  if (!v) return VENUS_SUBMIT_FAILED;
  const uint32_t flushes = flushes_;
  if (!bind_resources(*compute_, *v, VK_PIPELINE_BIND_POINT_COMPUTE)) return VENUS_SUBMIT_FAILED;
  if (flushes != flushes_ && !bind_resources(*compute_, *v, VK_PIPELINE_BIND_POINT_COMPUTE)) return VENUS_SUBMIT_FAILED;   // (a flush started a new command buffer: bound again)
  vk_.CmdBindPipeline(cb_, VK_PIPELINE_BIND_POINT_COMPUTE, v->pipeline);
  vk_.CmdDispatch(cb_, groups_x, groups_y, groups_z);
  ++work_[VenusWorkCounts::kDraws];
  barrier();   // (what the dispatch wrote is there for everything after it)
  return true;
}

// The work so far submitted and waited for, and the recording goes on in its command buffer begun anew (the constant chunks and the descriptor sets are free
// again). Only when a recording has used all the chunks of constants its slot may have, or the host has no more descriptor sets: what was recorded so far
// then runs before the caller's submit().
bool VenusCommands::flush_midway() {
  const bool resume = rendering_;
  end_stream_output();
  segments_close();
  if (rendering_) vk_.CmdEndRendering(cb_);
  rendering_ = false;
  mark_buffers(d_.lock_submit());
  ++work_[VenusWorkCounts::kMidwayFlushes];
  begun_ = false;
  const bool done = d_.finish_slot(*slot_, reset_from_, used_, false);
  for (uint32_t k = 0; k < VenusDevice::kPoolKinds; ++k) reset_from_[k] = used_[k];   // (the pools' queries so far keep their counts: read when the recording ends)
  release();
  if (!done) return VENUS_SUBMIT_FAILED;
  ++flushes_;
  ring_ = nullptr, ring_index_ = 0, ring_used_ = 0;
  constants_dirty_ = true;
  if (!d_.rebegin_slot(*slot_)) return VENUS_SUBMIT_FAILED;
  begun_ = true;
  bound_pipeline_ = nullptr;
  forget_sent();
  depth_bounds_dirty_ = true;
  if (resume) return resume_rendering();
  segments_open();
  return true;
}

// ---- queries --------------------------------------------------------------------------------------------------------------------------------------
void VenusCommands::segments_close() {
  for (uint32_t cat = 0; cat < kCategories; ++cat) segment_close(cat);
}

void VenusCommands::segment_close(uint32_t cat) {
  if (current_[cat] < 0) return;
  const Segment& seg = segments_[static_cast<uint64_t>(current_[cat])];
  if (cat == kCatOcclusion) vk_.CmdEndQuery(cb_, d_.query_pool_of(*slot_, VenusDevice::kPoolOcclusion), seg.index);
  else if (cat == kCatStatistics) vk_.CmdEndQuery(cb_, d_.query_pool_of(*slot_, VenusDevice::kPoolStatistics), seg.index);
  else vk_.CmdEndQueryIndexedEXT(cb_, d_.query_pool_of(*slot_, VenusDevice::kPoolStreams), seg.index, cat - kCatStream0);
  current_[cat] = -1;
}

void VenusCommands::segments_open() {
  for (uint32_t cat = 0; cat < kCategories; ++cat) segment_open(cat, false);
}

void VenusCommands::segment_open(uint32_t cat, bool no_fragment) {
  Segment seg;
  seg.category = cat;
  seg.no_fragment = no_fragment;
  bool any = false;
  for (uint32_t q = 0; q < kMaxOcclusionQueries; ++q)
    if ((open_[q / 64] >> (q % 64) & 1) && category_of(queries_[q].kind, queries_[q].stream) == cat) seg.open[q / 64] |= uint64_t{1} << (q % 64), any = true;
  if (!any) return;
  const VenusDevice::QueryPoolKind kind = cat == kCatOcclusion ? VenusDevice::kPoolOcclusion : cat == kCatStatistics ? VenusDevice::kPoolStatistics : VenusDevice::kPoolStreams;
  VkQueryPool pool = d_.query_pool_of(*slot_, kind);
  if (!pool || used_[kind] >= VenusDevice::kQuerySegments) return;   // (refused at the query's begin; or out of segments: the rest is not counted)
  seg.index = used_[kind]++;
  if (!segments_.push_back(seg)) return;
  current_[cat] = static_cast<int32_t>(segments_.count() - 1);
  if (cat == kCatStream0 + 0 || cat > kCatStream0) vk_.CmdBeginQueryIndexedEXT(cb_, pool, seg.index, 0, cat - kCatStream0);
  else vk_.CmdBeginQuery(cb_, pool, seg.index, cat == kCatOcclusion && d_.context().caps().occlusion_query_precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
}

bool VenusCommands::begin_query_now(uint32_t slot, QueryKind kind, uint32_t stream) {
  if (slot >= kMaxOcclusionQueries || static_cast<uint32_t>(kind) > static_cast<uint32_t>(QueryKind::PipelineStatistics) || queries_[slot].begun) return VENUS_SUBMIT_FAILED;
  UserQuery& q = queries_[slot];
  q.begun = true, q.kind = kind, q.stream = stream;
  any_queries_ = true;
  switch (kind) {
    case QueryKind::TimestampFrequency: q.synthetic = 1000000000ull; return true;
    case QueryKind::TimestampDisjoint: return true;   // (read when the recording is submitted: submit_recording)
    case QueryKind::Timestamp: return true;
    case QueryKind::Occlusion: case QueryKind::OcclusionPredicate: break;
    case QueryKind::SoPrimitivesWritten: case QueryKind::SoPrimitivesNeeded:
      if (!d_.query_pool_of(*slot_, VenusDevice::kPoolStreams)) return VENUS_SUBMIT_FAILED;
      break;
    default:
      if (!d_.query_pool_of(*slot_, VenusDevice::kPoolStatistics)) return VENUS_SUBMIT_FAILED;
      break;
  }
  segments_close();
  open_[slot / 64] |= uint64_t{1} << (slot % 64);
  order_[order_count_++] = static_cast<int32_t>(slot);
  segments_open();
  return true;
}

bool VenusCommands::end_query_now(bool named, uint32_t unit) {
  int32_t slot = -1;
  if (named) {
    slot = unit < kMaxOcclusionQueries ? static_cast<int32_t>(unit) : -1;
  } else {   // (the newest query still open)
    for (uint32_t i = order_count_; i > 0 && slot < 0; --i)
      if (!queries_[order_[i - 1]].ended) slot = order_[i - 1];
  }
  if (slot < 0 || !queries_[slot].begun || queries_[slot].ended) return VENUS_SUBMIT_FAILED;
  UserQuery& q = queries_[slot];
  q.ended = true;
  if (q.kind == QueryKind::Timestamp) {
    VkQueryPool pool = d_.query_pool_of(*slot_, VenusDevice::kPoolTimestamps);
    if (!pool || used_[VenusDevice::kPoolTimestamps] >= VenusDevice::kTimestamps) return VENUS_SUBMIT_FAILED;
    q.timestamp = used_[VenusDevice::kPoolTimestamps]++;
    vk_.CmdWriteTimestamp(cb_, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, q.timestamp);
    return true;
  }
  if (category_of(q.kind, q.stream) == ~0u) return true;
  segments_close();
  open_[slot / 64] &= ~(uint64_t{1} << (slot % 64));
  segments_open();
  return true;
}

// After the fence: every segment's counts, added up into the queries that were open while it ran, for the command buffer's query_value. (Before the next submit
// resets the pools.)
static bool count_queries(VenusDevice& d, VenusSlot& submit_slot, const uint32_t (&used)[VenusDevice::kPoolKinds], const RecordedQuery (&queries)[kMaxOcclusionQueries], const List<QuerySegment>& segments,
                   VenusCommands& rec, bool copied) {
  const uint32_t (&strides)[VenusDevice::kPoolKinds] = VenusDevice::kQueryResultWords;
  const ConstByteView copies = copied ? d.query_results_of(submit_slot) : ConstByteView();
  List<uint64_t> results[VenusDevice::kPoolKinds] = {List<uint64_t>(d.allocator()), List<uint64_t>(d.allocator()), List<uint64_t>(d.allocator()), List<uint64_t>(d.allocator())};
  for (uint32_t k = 0; k < VenusDevice::kPoolKinds; ++k) {
    if (!used[k]) continue;
    const uint64_t words = uint64_t{used[k]} * strides[k];
    for (uint64_t i = 0; i < words; ++i)
      if (!results[k].push_back(0)) return false;
    if (copied) {
      // (what the submit's own last commands copied out of the pool: no question to the host)
      ConstByteView bytes;
      if (!copies.try_subview({VenusDevice::query_results_offset(static_cast<VenusDevice::QueryPoolKind>(k)), words * 8}, &bytes)) [[unlikely]] return false;
      ByteReader reader(bytes);
      for (uint64_t& value : results[k]) value = reader.le64();
      continue;
    }
    if (d.vk().GetQueryPoolResults(d.device(), d.query_pool_of(submit_slot, static_cast<VenusDevice::QueryPoolKind>(k)), 0, used[k], words * 8, results[k].view().data(), strides[k] * 8,
                                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) != VK_SUCCESS)
      return false;
  }
  const double period = d.context().caps().timestamp_period;
  const uint32_t bits = d.context().caps().timestamp_valid_bits;
  for (uint32_t slot = 0; slot < kMaxOcclusionQueries; ++slot) {
    const RecordedQuery& q = queries[slot];
    if (!q.begun) continue;
    uint64_t values[kMaxQueryValues] = {};
    if (q.kind == QueryKind::TimestampFrequency || q.kind == QueryKind::TimestampDisjoint) {
      values[0] = q.synthetic;
    } else if (q.kind == QueryKind::Timestamp) {
      uint64_t ticks = results[VenusDevice::kPoolTimestamps][q.timestamp];
      if (bits && bits < 64) ticks &= (uint64_t{1} << bits) - 1;
      values[0] = static_cast<uint64_t>(static_cast<double>(ticks) * period);   // (nanoseconds)
    } else {
      const uint32_t cat = category_of(q.kind, q.stream);
      for (const QuerySegment& seg : segments) {
        if (seg.category != cat || !(seg.open[slot / 64] >> (slot % 64) & 1)) continue;
        if (cat == kQueryCatOcclusion) {
          values[0] += results[VenusDevice::kPoolOcclusion][seg.index];
        } else if (cat == kQueryCatStatistics) {
          for (uint32_t k = 0; k < kPipelineStatisticCount; ++k)
            if (!(seg.no_fragment && k == static_cast<uint32_t>(PipelineStatistic::PsInvocations)))
              values[k] += results[VenusDevice::kPoolStatistics][uint64_t{seg.index} * kPipelineStatisticCount + k];
        } else {
          values[0] += results[VenusDevice::kPoolStreams][uint64_t{seg.index} * 2 + (q.kind == QueryKind::SoPrimitivesWritten ? 0 : 1)];
        }
      }
      switch (q.kind) {
        case QueryKind::OcclusionPredicate: values[0] = values[0] ? 1 : 0; break;
        case QueryKind::IaVertices: values[0] = values[static_cast<uint32_t>(PipelineStatistic::IaVertices)]; break;
        case QueryKind::IaPrimitives: values[0] = values[static_cast<uint32_t>(PipelineStatistic::IaPrimitives)]; break;
        case QueryKind::VsInvocations: values[0] = values[static_cast<uint32_t>(PipelineStatistic::VsInvocations)]; break;
        case QueryKind::PsInvocations: values[0] = values[static_cast<uint32_t>(PipelineStatistic::PsInvocations)]; break;
        default: break;
      }
      if (q.kind != QueryKind::PipelineStatistics)
        for (uint32_t k = 1; k < kMaxQueryValues; ++k) values[k] = 0;
    }
    rec.set_query_values(slot, ArrayView<const uint64_t>(values));
  }
  return true;
}

bool VenusCommands::read_queries() {
  if (!any_queries_) return true;
  return count_queries(d_, *slot_, used_, queries_, segments_, *this, results_copied_) || VENUS_SUBMIT_FAILED;
}

// The submit's last commands: every pool's results into the slot's memory, where count_queries reads them once the submit has run. (Outside a rendering,
// every segment closed. Without the memory the host is asked instead.)
void VenusCommands::copy_query_results() {
  results_copied_ = false;
  if (!any_queries_) return;
  VenusMemory* memory = d_.query_results(*slot_);
  if (!memory) [[unlikely]] return;
  for (uint32_t k = 0; k < VenusDevice::kPoolKinds; ++k) {
    if (!used_[k]) continue;
    const VenusDevice::QueryPoolKind kind = static_cast<VenusDevice::QueryPoolKind>(k);
    vk_.CmdCopyQueryPoolResults(cb_, d_.query_pool_of(*slot_, kind), 0, used_[k], memory->buffer, VenusDevice::query_results_offset(kind), uint64_t{VenusDevice::kQueryResultWords[k]} * 8,
                                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
  }
  results_copied_ = true;
}

// For a submit left running: what count_queries needs, handed to the device, which counts once it has waited for the submit (VenusDevice::settle_locked).
bool VenusCommands::defer_counts() {
  if (!any_queries_) return true;
  VenusQueryReadback* r = d_.query_readback(*slot_);
  if (!r) [[unlikely]] return VENUS_SUBMIT_FAILED;
  r->segments.clear();
  for (const Segment& seg : segments_)
    if (!r->segments.push_back(seg)) [[unlikely]] {
      r->segments.clear();
      return VENUS_SUBMIT_FAILED;
    }
  for (uint32_t k = 0; k < VenusDevice::kPoolKinds; ++k) r->used[k] = used_[k];
  r->copied = results_copied_;
  for (uint32_t slot = 0; slot < kMaxOcclusionQueries; ++slot) r->queries[slot] = queries_[slot];
  r->commands = this;
  set_results_pending(true);
  return true;
}

// ---- resolves ------------------------------------------------------------------------------------------------------------------------------------------
// VirglDevice's rules: outside a pass, a multisampled source and a single-sampled destination of one extent; colour to the average (or, with the resolve modes, the
// least or greatest sample), depth (and stencil) from sample 0 only. Queries do not count what a resolve does.
bool VenusCommands::resolve_now(VenusImage* dst, VenusImage* src, ResolveMode mode, uint32_t layer) {
  if (in_pass_ || !dst || !src || dst->desc().samples != 1 || src->desc().samples < 2 || dst->extent().width != src->extent().width ||
      dst->extent().height != src->extent().height || layer >= src->layer_count())
    return VENUS_SUBMIT_FAILED;
  const bool depth = src->format() == Format::D32Float;
  if (depth != (dst->format() == Format::D32Float)) return VENUS_SUBMIT_FAILED;
  if (depth ? mode != ResolveMode::Sample0 : mode == ResolveMode::Sample0) return VENUS_SUBMIT_FAILED;
  const Extent2D e = dst->extent();
  segments_close();
  bool ok = true;
  if (depth) {
    // (a rendering with no draws whose end resolves the depth - and the stencil, when both have it - from sample 0)
    if (!(dst->desc().usage & kImageDepthAttachment)) ok = false;
    VkRenderingAttachmentInfo dz = vk_struct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    if (ok) {
      dz.imageView = src->target_view(0, layer, 1);
      dz.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      dz.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
      dz.resolveImageView = dst->target_view(0, 0, 1);
      dz.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
      dz.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, dz.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      ok = dz.imageView && dz.resolveImageView;
    }
    if (ok) {
      VkRenderingAttachmentInfo st = dz;
      const bool stencil = src->desc().stencil && dst->desc().stencil;
      if (!stencil) st.resolveMode = VK_RESOLVE_MODE_NONE, st.resolveImageView = nullptr;
      VkRenderingInfo ri = vk_struct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
      ri.renderArea = {{0, 0}, {e.width, e.height}};
      ri.layerCount = 1;
      ri.pDepthAttachment = &dz;
      ri.pStencilAttachment = src->desc().stencil ? &st : nullptr;
      if (src->desc().stencil && !dst->desc().stencil) ok = false;   // (a stencil source into a depth-only destination: the formats of a rendering's resolve must match)
      if (ok) {
        vk_.CmdBeginRendering(cb_, &ri);
        vk_.CmdEndRendering(cb_);
      }
    }
  } else if (mode == ResolveMode::Average) {
    VkImageResolve r{};
    r.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, layer, 1};
    r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.extent = {e.width, e.height, 1};
    if (src->vk_format() == dst->vk_format()) {
      vk_.CmdResolveImage(cb_, src->image(), VK_IMAGE_LAYOUT_GENERAL, dst->image(), VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    } else {
      // (resolved into an image of the source's format, then blitted into the destination's: the blit converts, as GL's resolve blit does)
      VenusImage* scratch = d_.resolve_scratch(src->format(), e);
      if (!scratch) ok = false;
      if (ok) {
        vk_.CmdResolveImage(cb_, src->image(), VK_IMAGE_LAYOUT_GENERAL, scratch->image(), VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        barrier();
        VkImageBlit b{};
        b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        b.srcOffsets[1] = b.dstOffsets[1] = {static_cast<int32_t>(e.width), static_cast<int32_t>(e.height), 1};
        vk_.CmdBlitImage(cb_, scratch->image(), VK_IMAGE_LAYOUT_GENERAL, dst->image(), VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
      }
    }
  } else {
    // the least or greatest sample: a full-screen draw into the destination (of layer 0: the draw's texture is the whole image)
    VenusPipeline* rp = (dst->desc().usage & kImageColorAttachment) && layer == 0 ? d_.extreme_resolve_pipeline(dst->vk_format(), src->desc().samples, mode == ResolveMode::Max) : nullptr;
    VenusVariantKey key;
    key.unit_type[0] = static_cast<uint8_t>(value_of(src->format()));
    key.color_format[0] = dst->vk_format();
    key.topology = static_cast<uint32_t>(PrimitiveTopology::TriangleList);
    VenusPipeline::Variant* v = rp ? rp->variant(key) : nullptr;
    VkImageView target = v ? dst->target_view(0, 0, 1) : nullptr;
    ok = target != nullptr;
    if (ok) {
      VkRenderingAttachmentInfo color = vk_struct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
      color.imageView = target, color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      VkRenderingInfo ri = vk_struct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
      ri.renderArea = {{0, 0}, {e.width, e.height}};
      ri.layerCount = 1, ri.colorAttachmentCount = 1, ri.pColorAttachments = &color;
      const BoundTexture saved = textures_[0];
      textures_[0] = BoundTexture();
      textures_[0].image = src;
      const ConstByteView saved_constants = constants_;
      constants_ = ConstByteView();
      constants_dirty_ = true;
      const uint32_t flushes = flushes_;
      ok = bind_resources(*rp, *v, VK_PIPELINE_BIND_POINT_GRAPHICS);
      if (ok && flushes != flushes_) ok = bind_resources(*rp, *v, VK_PIPELINE_BIND_POINT_GRAPHICS);
      if (ok) {
        vk_.CmdBeginRendering(cb_, &ri);
        vk_.CmdBindPipeline(cb_, VK_PIPELINE_BIND_POINT_GRAPHICS, v->pipeline);
        const VkViewport vp = {0, 0, static_cast<float>(e.width), static_cast<float>(e.height), 0, 1};
        const VkRect2D sc = {{0, 0}, {e.width, e.height}};
        const uint32_t count = d_.context().caps().multi_viewport ? kMaxViewports : 1;
        VkViewport vps[kMaxViewports];
        VkRect2D scs[kMaxViewports];
        for (uint32_t i = 0; i < count; ++i) vps[i] = vp, scs[i] = sc;
        vk_.CmdSetViewport(cb_, 0, count, vps);
        vk_.CmdSetScissor(cb_, 0, count, scs);
        vk_.CmdSetStencilReference(cb_, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
        if (features2_ & kFeature2ShadingRate) {   // (every pixel shaded: the draws set their own rate again)
          const VkExtent2D one = {1, 1};
          const VkFragmentShadingRateCombinerOpKHR keep[2] = {VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR, VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR};
          vk_.CmdSetFragmentShadingRateKHR(cb_, &one, keep);
        }
        if (d_.context().caps().depth_bounds) {   // (the pipeline's dynamic state: the test off for the resolve, the user's set again before the next draw)
          vk_.CmdSetDepthBoundsTestEnable(cb_, VK_FALSE);
          vk_.CmdSetDepthBounds(cb_, 0.0f, 1.0f);
          depth_bounds_dirty_ = true;
        }
        vk_.CmdDraw(cb_, 3, 1, 0, 0);
        vk_.CmdEndRendering(cb_);
      }
      textures_[0] = saved;
      constants_ = saved_constants;
      constants_dirty_ = true;
      bound_pipeline_ = nullptr;
      forget_sent();   // (the draws above set their own viewport, stencil reference and shading rate)
    }
  }
  barrier();
  segments_open();
  return ok || VENUS_SUBMIT_FAILED;
}

// ---- the depth bounds test and copies of samples ---------------------------------------------------------------------------------------------------------
void VenusCommands::set_depth_bounds_state() {
  depth_bounds_dirty_ = false;
  if (!d_.context().caps().depth_bounds) return;
  // (Vulkan tests the bounds only where there is a depth buffer, as Direct3D does)
  vk_.CmdSetDepthBoundsTestEnable(cb_, depth_bounds_ ? VK_TRUE : VK_FALSE);
  vk_.CmdSetDepthBounds(cb_, depth_min_, depth_max_);
}

// A region of a multisampled image, every sample of each pixel (a depth image's depth and stencil), to (x, y) of another of the same format and samples, outside a
// pass (kFeature2SampleCopies: Direct3D 12's D3D12_RESOLVE_MODE_DECOMPRESS).
bool VenusCommands::copy_samples_now(VenusImage* dst, VenusImage* src, const Rect2D& r, uint32_t x, uint32_t y) {
  if (in_pass_ || !dst || !src || dst == src || dst->format() != src->format() || dst->desc().samples != src->desc().samples || src->desc().samples < 2 ||
      dst->desc().stencil != src->desc().stencil)
    return VENUS_SUBMIT_FAILED;
  const Extent2D se = src->extent(), de = dst->extent();
  if (r.x < 0 || r.y < 0 || r.width == 0 || r.height == 0 || uint64_t{static_cast<uint32_t>(r.x)} + r.width > se.width ||
      uint64_t{static_cast<uint32_t>(r.y)} + r.height > se.height || uint64_t{x} + r.width > de.width || uint64_t{y} + r.height > de.height)
    return VENUS_SUBMIT_FAILED;
  barrier();
  VkImageCopy region{};
  region.srcSubresource = {src->aspect(), 0, 0, 1};
  region.srcOffset = {r.x, r.y, 0};
  region.dstSubresource = {dst->aspect(), 0, 0, 1};
  region.dstOffset = {static_cast<int32_t>(x), static_cast<int32_t>(y), 0};
  region.extent = {r.width, r.height, 1};
  vk_.CmdCopyImage(cb_, src->image(), VK_IMAGE_LAYOUT_GENERAL, dst->image(), VK_IMAGE_LAYOUT_GENERAL, 1, &region);
  barrier();
  return true;
}

// A region of a level's layer of one image into another's, texel for texel (ICommandBuffer::copy_image): between images the device keeps the same way.
bool VenusCommands::copy_image_now(VenusImage* dst, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, VenusImage* src, uint32_t source_level, uint32_t source_layer, const Rect2D& r) {
  if (in_pass_ || !dst || !src || !dst->copies_from(*src)) return VENUS_SUBMIT_FAILED;
  if (level >= dst->mip_levels() || source_level >= src->mip_levels() || layer >= dst->desc().layers || source_layer >= src->desc().layers) return VENUS_SUBMIT_FAILED;
  const uint32_t sw = mip_extent(src->extent().width, source_level), sh = mip_extent(src->extent().height, source_level);
  const uint32_t dw = mip_extent(dst->extent().width, level), dh = mip_extent(dst->extent().height, level);
  if (r.x < 0 || r.y < 0 || r.width == 0 || r.height == 0 || uint64_t{static_cast<uint32_t>(r.x)} + r.width > sw || uint64_t{static_cast<uint32_t>(r.y)} + r.height > sh ||
      uint64_t{x} + r.width > dw || uint64_t{y} + r.height > dh)
    return VENUS_SUBMIT_FAILED;
  barrier();
  VkImageCopy region{};
  region.srcSubresource = {src->aspect(), source_level, source_layer, 1};
  region.srcOffset = {r.x, r.y, 0};
  region.dstSubresource = {dst->aspect(), level, layer, 1};
  region.dstOffset = {static_cast<int32_t>(x), static_cast<int32_t>(y), 0};
  region.extent = {r.width, r.height, 1};
  vk_.CmdCopyImage(cb_, src->image(), VK_IMAGE_LAYOUT_GENERAL, dst->image(), VK_IMAGE_LAYOUT_GENERAL, 1, &region);
  barrier();
  return true;
}

// ---- stream output -------------------------------------------------------------------------------------------------------------------------------
// VirglDevice's rules: an append starts where the buffer's last stream output ended, which is not known for a buffer that is a target earlier in the same submit
// (refused) or whose end is not known (refused); a slot bound again with the same buffer and an append goes on.
bool VenusCommands::bind_stream_output_now(uint32_t unit, VenusBuffer* b, uint64_t offset, uint64_t end) {
  if (unit >= kMaxStreamOutputBuffers) return VENUS_SUBMIT_FAILED;
  end_stream_output();
  Target& t = so_[unit];
  if (!b) {
    t = Target();
    return true;
  }
  if (!d_.context().caps().transform_feedback) return VENUS_SUBMIT_FAILED;
  if (offset == kStreamOutputAppend && t.buffer == b && t.end == end) return true;   // (it goes on)
  uint64_t start = offset;
  if (offset == kStreamOutputAppend) {
    for (uint32_t i = 0; i < fill_count_; ++i)
      if (fills_[i].buffer == b) return VENUS_SUBMIT_FAILED;
    start = b->stream_output_filled();
    if (start == kStreamOutputAppend) return VENUS_SUBMIT_FAILED;
  }
  const uint64_t limit = end < b->size() ? end : b->size();
  uint32_t slot = 0;
  if (start > b->size() || start > 0xFFFFFFFFu || fill_count_ >= kMaxFills || !new_slot(&slot)) return VENUS_SUBMIT_FAILED;
  VenusMemory* counters = d_.stream_output_counters(*slot_);
  if (!counters) return VENUS_SUBMIT_FAILED;
  ArrayView<uint32_t> words;
  if (!ByteView(counters->map, counters->size).try_cast<uint32_t>(&words)) return VENUS_SUBMIT_FAILED;
  words[slot] = static_cast<uint32_t>(start);   // (Vulkan's counter is a byte offset into the binding, which starts at the buffer's start)
  t.buffer = b;
  t.counter = slot;
  t.fill = fill_count_;
  t.end = end;
  fills_[fill_count_++] = {b, slot, limit};
  return true;
}

namespace {
// The vertices of one primitive the pipeline's stream output writes: its geometry shader's output primitive (points, line strips, triangle strips).
uint32_t output_vertices(const VenusPipeline& p) {
  const VenusShaderModule* gs = static_cast<const VenusShaderModule*>(p.desc().geometry_shader);
  if (!gs) return 0;
  const uint32_t out = gs->program().get(tgsi::Property::GsOutputPrimitive);
  return out == 0 ? 1u : out == 1 || out == 3 ? 2u : 3u;
}
}  // namespace

bool VenusCommands::begin_stream_output(VenusPipeline& p) {
  if (!rendering_) return VENUS_SUBMIT_FAILED;
  VenusMemory* counters = d_.stream_output_counters(*slot_);
  if (!counters) return VENUS_SUBMIT_FAILED;
  VkBuffer buffers[kMaxStreamOutputBuffers], counter_buffers[kMaxStreamOutputBuffers];
  VkDeviceSize offsets[kMaxStreamOutputBuffers], sizes[kMaxStreamOutputBuffers], counter_offsets[kMaxStreamOutputBuffers];
  uint32_t used = 0;   // (the slots up to the last bound one; an unbound slot below it is bound to the counters' buffer with no room)
  for (uint32_t s = 0; s < kMaxStreamOutputBuffers; ++s)
    if (so_[s].buffer) used = s + 1;
  if (!used) return true;   // (nothing bound: nothing is written)
  const uint32_t vertices = output_vertices(p);
  for (uint32_t s = 0; s < used; ++s) {
    if (so_[s].buffer) {
      // (the binding is the buffer up to the bound end and one byte more: records are whole words, so none ends in that byte, and a host that takes a record
      // ending exactly at the binding's end for one that does not fit - RADV seems to - writes it; the buffer has the room, VenusDevice::create_buffer)
      const Fill& f = fills_[so_[s].fill];
      uint32_t write = 0;
      if (!new_slot(&write)) return VENUS_SUBMIT_FAILED;
      if (!so_draws_.push_back({so_[s].fill, so_[s].counter, write, vertices * p.desc().stream_output_stride[s]})) return VENUS_SUBMIT_FAILED;
      buffers[s] = so_[s].buffer->buffer(), offsets[s] = 0, sizes[s] = f.limit < so_[s].buffer->room() ? f.limit + 1 : f.limit;
      if (sizes[s] == 0) return VENUS_SUBMIT_FAILED;   // (Vulkan takes no empty binding)
      counter_buffers[s] = counters->buffer, counter_offsets[s] = uint64_t{so_[s].counter} * 4;
      so_counter_offsets_[s] = uint64_t{write} * 4;
      so_[s].counter = write;
    } else {
      buffers[s] = counters->buffer, offsets[s] = counters->size - 4, sizes[s] = 4;
      counter_buffers[s] = nullptr, counter_offsets[s] = 0;
      so_counter_offsets_[s] = 0;
    }
    so_counter_buffers_[s] = counter_buffers[s];
  }
  vk_.CmdBindTransformFeedbackBuffersEXT(cb_, 0, used, buffers, offsets, sizes);
  vk_.CmdBeginTransformFeedbackEXT(cb_, 0, used, counter_buffers, counter_offsets);   // (from the slots with each binding's start ...)
  so_active_ = true;
  so_used_ = used;
  return true;
}

void VenusCommands::end_stream_output() {
  if (!so_active_) return;
  vk_.CmdEndTransformFeedbackEXT(cb_, 0, so_used_, so_counter_buffers_, so_counter_offsets_);   // (... into new ones)
  so_active_ = false;
}

// After the fence: where each buffer's last binding got to, Direct3D's way - after the last whole primitive written, which on a host that moved the counter to the
// binding's end when a primitive did not fit is the draw's start and the primitives that fitted there (the host writes them in order until one does not).
void VenusCommands::stream_output_results() {
  VenusMemory* counters = fill_count_ ? d_.stream_output_counters(*slot_) : nullptr;
  if (!counters) return;
  ArrayView<uint32_t> words;
  if (!ByteView(counters->map, counters->size).try_cast<uint32_t>(&words)) return;
  for (uint32_t i = 0; i < fill_count_; ++i) {
    bool later = false;
    for (uint32_t j = i + 1; j < fill_count_; ++j) later = later || fills_[j].buffer == fills_[i].buffer;
    if (later) continue;
    const uint64_t limit = fills_[i].limit;
    uint64_t at = words[fills_[i].start_slot];
    bool full = false;
    for (const SoDraw& d : so_draws_) {
      if (d.fill != i || full) continue;
      const uint64_t got = words[d.write];
      if (got <= limit && got % 4 == 0 && got >= at) {
        at = got;
      } else {   // (a primitive did not fit: nothing more is written to this binding, by the host or by Direct3D)
        full = true;
        if (d.primitive_bytes && at <= limit) at += (limit - at) / d.primitive_bytes * d.primitive_bytes;
      }
    }
    fills_[i].buffer->set_stream_output_filled(at <= fills_[i].buffer->size() ? at : kStreamOutputAppend);
  }
}

// ---- gap pass 5: sample positions, coarse shading ------------------------------------------------------------------------------------------------------
// The positions (kFeature2SamplePositions): `samples` samples of `pixels` pixels (1, or 4 for a 2 x 2 quad; 0: the standard ones again).
bool VenusCommands::set_sample_positions_now(uint32_t samples, uint32_t pixels, ArrayView<const SamplePosition> positions) {
  if (!(features2_ & kFeature2SamplePositions)) return VENUS_SUBMIT_FAILED;
  constants_dirty_ = true;   // (the rasterizer's row says whether a centre pattern pass still has its samples at the centre)
  if (pixels == 0) {
    positions_samples_ = positions_pixels_ = 0;
    return true;
  }
  if ((pixels != 1 && pixels != 4) || (samples != 1 && samples != 2 && samples != 4 && samples != 8 && samples != 16) || uint64_t{samples} * pixels > kMaxSamplePositions) return VENUS_SUBMIT_FAILED;
  for (uint32_t i = 0; i < samples * pixels; ++i) {
    positions_[i] = positions[i];   // (the caller has that many: set_sample_positions)
    if (positions_[i].x < -8 || positions_[i].x > 7 || positions_[i].y < -8 || positions_[i].y > 7) return VENUS_SUBMIT_FAILED;
  }
  positions_samples_ = samples, positions_pixels_ = pixels;
  return true;
}

// Whether the draws of the pass take the positions set: those of the pass's sample count, for a pipeline that multisamples (one that does not puts every sample at
// the pixel's centre) or a pass of one sample.
// A target of the centre pattern (ImageDesc::centre_samples) has its samples at the pixel's centre where no positions of its count are set: the same state, with
// those locations (set_sample_locations).
bool VenusCommands::custom_locations() const {
  if (!in_pass_ || !pipeline_ || target_count_ == 0) return false;
  if (samples_ > 1 && !pipeline_->desc().multisample) return false;
  return positions_set() || centre_pass();
}
// Whether positions were set for the pass's sample count.
bool VenusCommands::positions_set() const {
  return positions_pixels_ != 0 && target_count_ != 0 && positions_samples_ == samples_;
}
// Whether the pass's targets are of the centre pattern.
bool VenusCommands::centre_pass() const {
  if (!in_pass_ || target_count_ == 0) return false;
  for (uint32_t t = 0; t < target_count_; ++t)
    if (targets_[t] && targets_[t]->desc().centre_samples) return true;
  return depth_ && depth_->desc().centre_samples;
}

void VenusCommands::set_sample_locations() {
  // (Direct3D's sixteenths of a pixel from its centre, -8 .. 7, +y down, are Vulkan's 0 .. 15/16 from its top left corner; a quad's patterns are a 2 x 2 grid in
  // Direct3D's order - upper left, upper right, lower left, lower right -, which is Vulkan's: pixel (x, y) of the grid at (x + y * 2) * samples)
  VkSampleLocationEXT at[kMaxSamplePositions];
  const bool set = positions_set();   // (else a centre pattern pass: every sample of its count at the centre)
  const uint32_t samples = set ? positions_samples_ : samples_, pixels = set ? positions_pixels_ : 1u;
  const uint32_t n = samples * pixels;
  for (uint32_t i = 0; i < n && i < kMaxSamplePositions; ++i) at[i] = set ? VkSampleLocationEXT{(positions_[i].x + 8) / 16.0f, (positions_[i].y + 8) / 16.0f} : VkSampleLocationEXT{0.5f, 0.5f};
  VkSampleLocationsInfoEXT info = vk_struct<VkSampleLocationsInfoEXT>(VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT);
  info.sampleLocationsPerPixel = static_cast<VkSampleCountFlagBits>(samples);
  info.sampleLocationGridSize = pixels == 4 ? VkExtent2D{2, 2} : VkExtent2D{1, 1};
  info.sampleLocationsCount = n;
  info.pSampleLocations = at;
  vk_.CmdSetSampleLocationsEXT(cb_, &info);
}

// Coarse shading (kFeature2ShadingRate): Direct3D's rate is Vulkan's fragment size in the same log2 axes ((x << 2) | y), and its combiners are Vulkan's in the
// same places (PASSTHROUGH keeps, OVERRIDE replaces, MIN, MAX; SUM adds the axes' logarithms, which is MUL of the sizes). Set before every draw: the state is
// dynamic in every pipeline of the device.
void VenusCommands::set_fragment_shading_rate() {
  if (!(features2_ & kFeature2ShadingRate)) return;
  auto op = [](ShadingRateCombiner c) {
    switch (c) {
      case ShadingRateCombiner::Passthrough: return VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR;
      case ShadingRateCombiner::Override: return VK_FRAGMENT_SHADING_RATE_COMBINER_OP_REPLACE_KHR;
      case ShadingRateCombiner::Min: return VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MIN_KHR;
      case ShadingRateCombiner::Max: return VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MAX_KHR;
      case ShadingRateCombiner::Sum: return VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MUL_KHR;
    }
    return VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR;
  };
  const uint32_t rate = valid_shading_rate(rate_) ? rate_ : 0;
  const VkExtent2D size = {shading_rate_x(rate), shading_rate_y(rate)};
  // (without a shading-rate image the image's rate is 1x1, which Vulkan's attachment rate is when the rendering has none)
  const VkFragmentShadingRateCombinerOpKHR ops[2] = {op(rate_primitive_), op(rate_image_combiner_)};
  if (sent_.rate && sent_.rate_size.width == size.width && sent_.rate_size.height == size.height && sent_.rate_ops[0] == ops[0] && sent_.rate_ops[1] == ops[1]) return;
  vk_.CmdSetFragmentShadingRateKHR(cb_, &size, ops);
  sent_.rate = true, sent_.rate_size = size, sent_.rate_ops[0] = ops[0], sent_.rate_ops[1] = ops[1];
}

// The shading-rate image of the draws that follow (an R8_UINT image of one level, one sample; nullptr: none). Inside a pass the rendering ends and resumes with it.
bool VenusCommands::set_shading_rate_image_now(VenusImage* image) {
  if (!(features2_ & kFeature2ShadingRate)) return VENUS_SUBMIT_FAILED;
  if (image && (image->format() != Format::R8Uint || image->mip_levels() != 1 || image->desc().samples != 1 || image->desc().kind != TextureKind::Texture2D)) return VENUS_SUBMIT_FAILED;
  if (image == rate_image_) return true;
  rate_image_ = image;
  if (!rendering_) return true;
  end_stream_output();
  segments_close();
  vk_.CmdEndRendering(cb_);
  rendering_ = false;
  barrier();
  return resume_rendering();
}

// Before a rendering: the shading-rate image's tiles (kShadingRateTileSize pixels) into the attachment's texels (the host's texel size, a divisor of the tile):
// each tile is (16 / texel)^2 texels of its rate, and everything past the image is 1x1 (0). False when it cannot be made.
bool VenusCommands::prepare_rate_attachment() {
  rate_attached_ = false;
  if (!rate_image_) return true;
  const VenusDevice::RateAttachment* a = d_.rate_attachment();
  if (!a) return VENUS_SUBMIT_FAILED;
  const uint32_t texel = d_.context().caps().shading_rate_texel, scale = kShadingRateTileSize / texel;
  barrier();
  const VkClearColorValue zero = {};
  const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vk_.CmdClearColorImage(cb_, a->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
  barrier();
  uint32_t w = rate_image_->extent().width, h = rate_image_->extent().height;
  if (w > a->width / scale) w = a->width / scale;
  if (h > a->height / scale) h = a->height / scale;
  VkImageBlit b{};
  b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  b.srcOffsets[1] = {static_cast<int32_t>(w), static_cast<int32_t>(h), 1};
  b.dstOffsets[1] = {static_cast<int32_t>(w * scale), static_cast<int32_t>(h * scale), 1};
  vk_.CmdBlitImage(cb_, rate_image_->image(), VK_IMAGE_LAYOUT_GENERAL, a->image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
  barrier();
  rate_attached_ = true;
  return true;
}

// The buffers the commands use are this submit's until it is through: their memory waits for it (VenusBuffer::map), and no longer for a submit that does not
// use them. (All of them at each submit of the recording: one that ran what it had midway has a new number for the rest.)
void VenusCommands::mark_buffers(uint64_t serial) {
  for (VenusBuffer* b : buffers_.view()) b->used_by(serial);
}

// The recording's end: its command buffer goes to the queue. Left running when nothing has to be read back from it at once (no stream output's end, no
// disjoint clock) - its queries are counted when it has been waited for, and what it made for itself goes then; a caller that waits for it does so in
// VenusDevice::submit_finish, with nobody kept out of the device. Otherwise waited for here.
bool VenusCommands::submit_recording() {
  awaited_serial_ = 0;
  if (consumed_) [[unlikely]] {   // (submitted already: there is nothing recorded to run)
    __atomic_store_n(&g_submit_failure_line, static_cast<uint32_t>(__LINE__), __ATOMIC_RELAXED);
    return false;
  }
  (void)live();   // (a recording without commands is a submit all the same: the staged writes go in, and it is waited for like any other)
  consumed_ = true;
  if (!slot_) [[unlikely]] {
    __atomic_store_n(&g_submit_failure_line, failure_, __ATOMIC_RELAXED);
    return false;
  }
  bool ok = failure_ == 0;
  if (ok && in_pass_) ok = VENUS_SUBMIT_FAILED;   // (a pass left open)
  bool disjoint = false;
  const uint64_t interrupted = d_.clock_interrupted() ? 1 : 0;
  for (UserQuery& q : queries_) {
    if (q.begun && !q.ended) ok = VENUS_SUBMIT_FAILED;   // (a query left open fails the submit, as on virgl)
    if (q.begun && q.kind == QueryKind::TimestampDisjoint) {
      // (whether the clock was interrupted up to this submit, which then clears it: read here, not when the query was recorded, so that an interruption
      // between the two is reported once and not lost)
      q.synthetic = interrupted;
      disjoint = true;
    }
  }
  bool done = false;
  if (begun_) {
    end_stream_output();
    segments_close();
    if (rendering_) vk_.CmdEndRendering(cb_);
    rendering_ = false;
    if (ok) copy_query_results();
    // (a caller that waits needs threads to wait without the queue: before there are any, the submit is waited for here)
    const bool leave_running = ok && (defer_completion_ || kernel::running()) && fill_count_ == 0 && !disjoint && retire() && defer_counts();
    client_ = gpusched::caller().client;
    const uint64_t serial = d_.lock_submit();
    mark_buffers(serial);
    ++work_[VenusWorkCounts::kSubmits];
    for (uint32_t i = 0; i < VenusWorkCounts::kCount; ++i) {
      if (work_[i]) venus_count(i, work_[i]);
      work_[i] = 0;
    }
    begun_ = false;
    done = d_.finish_slot(*slot_, reset_from_, used_, leave_running);
    if (leave_running && done) {
      if (!defer_completion_) awaited_serial_ = serial;
      slot_ = nullptr, cb_ = nullptr;   // (the device's now: settled when somebody waits for the submit)
      return true;
    }
  }
  release();
  bool result = ok && done;
  if (result) {
    stream_output_results();
    if (disjoint) d_.clear_clock_interrupted();
    result = read_queries();
  }
  d_.release_slot(*slot_);
  slot_ = nullptr, cb_ = nullptr;
  if (!result) __atomic_store_n(&g_submit_failure_line, failure_, __ATOMIC_RELAXED);   // (0: the host refused the submit itself)
  return result;
}

// ---- the queue ------------------------------------------------------------------------------------------------------------------------------------------------
uint64_t VenusDevice::lock_submit() {
  queue_lock_.lock();
  return submit_serial_ + 1;
}

bool VenusDevice::finish_slot(VenusSlot& slot, const uint32_t (&reset_from)[kPoolKinds], const uint32_t (&reset_to)[kPoolKinds], bool leave_running) {
  const uint64_t serial = submit_serial_ + 1;
  VkCommandBuffer buffers[2] = {};
  uint32_t count = 0;
  bool ok = true;
  // (what runs ahead of the recording's commands: the query pools it counts in reset - which cannot be done inside a rendering, where its first query may
  // begin -, and the buffer and image writes that did not wait for the submits before this one copied in: stage_write)
  bool resets = false;
  for (uint32_t k = 0; k < kPoolKinds; ++k) resets = resets || (reset_to[k] > reset_from[k] && slot.pools[k]);
  if (resets || staged_pending()) {
    const VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    ok = vk().BeginCommandBuffer(slot.ahead, &bi) == VK_SUCCESS;
    slot.ahead_used = true;
    if (ok) {
      for (uint32_t k = 0; k < kPoolKinds; ++k)
        if (reset_to[k] > reset_from[k] && slot.pools[k]) vk().CmdResetQueryPool(slot.ahead, slot.pools[k], reset_from[k], reset_to[k] - reset_from[k]);
      copy_staged(slot.ahead, serial);
      ok = vk().EndCommandBuffer(slot.ahead) == VK_SUCCESS;
    }
    buffers[count++] = slot.ahead;
  }
  VkMemoryBarrier2 mb = vk_struct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
  mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
  mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT;
  mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_READ_BIT;
  VkDependencyInfo di = vk_struct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  di.memoryBarrierCount = 1, di.pMemoryBarriers = &mb;
  // (the submit's last command writes its number where the kernel reads it without asking: VenusDevice::executed)
  vk().CmdFillBuffer(slot.cb, feedback_.buffer, 0, 4, static_cast<uint32_t>(serial));
  vk().CmdPipelineBarrier2(slot.cb, &di);
  ok = vk().EndCommandBuffer(slot.cb) == VK_SUCCESS && ok;
  buffers[count++] = slot.cb;
  ++submit_serial_;   // (its number, submitted or not: what the recording marked its buffers with)
  if (ok) {
    VkSubmitInfo si = vk_struct<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    si.commandBufferCount = count, si.pCommandBuffers = buffers;
    ok = vk().QueueSubmit(ctx_.queue(), 1, &si, slot.fence) == VK_SUCCESS;
    if (ok) last_submitted_ = submit_serial_;
    if (ok && leave_running) {
      // (the GPU goes on with it while its caller records the next; the recording after kSubmitSlots of them waits for it - acquire_slot -, as do the memory
      // of the buffers it uses, image transfers, the destroys and a count asked of its command buffer; it is reset then)
      slot.state = VenusSlot::State::Pending;
      slot.serial = submit_serial_;
      slot.client = gpusched::caller().client;
      queue_lock_.unlock();
      return true;
    }
    ok = ok && wait_fence(slot.fence);
  }
  // (the ones before it are through too when its fence is signalled; else each is waited for)
  while (VenusSlot* oldest = oldest_pending_locked()) settle_slot_locked(*oldest, ok);
  if (leave_running) finish_readback_locked(slot, false);   // (not submitted: no counts)
  slot_done_locked(slot);
  __atomic_store_n(&done_serial_, submit_serial_, __ATOMIC_RELEASE);
  queue_lock_.unlock();
  return ok;
}

bool VenusDevice::submit(ICommandBuffer* commands) { return submit_start(commands) && submit_finish(commands); }

bool VenusDevice::submit_start(ICommandBuffer* commands) {
  if (!commands) [[unlikely]] return false;
  return static_cast<VenusCommands*>(commands)->submit_recording();
}

// (the submit was left running for a caller that waits for it: waited for here, with nothing of the device held)
bool VenusDevice::submit_finish(ICommandBuffer* commands) {
  VenusCommands* c = static_cast<VenusCommands*>(commands);
  const uint64_t serial = c->take_awaited_serial();
  if (!serial) return true;   // (waited for by submit_start itself, or not waited for at all)
  if (!wait_submit_ran(serial, c->client())) [[unlikely]] {
    __atomic_store_n(&g_submit_failure_line, static_cast<uint32_t>(__LINE__), __ATOMIC_RELAXED);
    return false;
  }
  if (c->results_pending()) settle_submit(serial);   // (its counts: in the command buffer when submit() returns)
  return true;
}

// ---- command buffers ------------------------------------------------------------------------------------------------------------------------------------------
ICommandBuffer* VenusDevice::create_command_buffer() {
  VenusCommands* spare = nullptr;
  spare_lock_.lock();
  if (spare_commands_.count()) {
    spare = spare_commands_[spare_commands_.count() - 1];
    (void)spare_commands_.remove_at(spare_commands_.count() - 1);
  }
  spare_lock_.unlock();
  if (spare) return spare;   // (as a new one is: destroy_command_buffer left it so)
  void* memory = allocator_.allocate_aligned(sizeof(VenusCommands), alignof(VenusCommands));
  if (!memory) [[unlikely]] return nullptr;
  return new (memory) VenusCommands(*this, allocator_);
}

void VenusDevice::destroy_command_buffer(ICommandBuffer* commands) {
  if (!commands) return;
  recycle_commands(static_cast<VenusCommands*>(commands));
}

// A command buffer nobody has any more becomes a new one for the next create_command_buffer, or goes.
void VenusDevice::recycle_commands(VenusCommands* c) {
  c->reset_recording();   // (nothing recorded, no results: waits for the counts of a submit left running, gives back the slot of a recording not submitted)
  c->defer_completion(false);
  spare_lock_.lock();
  const bool kept = spare_commands_.count() < kSpareCommands && spare_commands_.push_back(c);
  spare_lock_.unlock();
  if (kept) return;
  free_commands(c);
}

void VenusDevice::free_commands(VenusCommands* c) {
  c->~VenusCommands();
  allocator_.deallocate(c);
}

uint32_t VenusDevice::last_submit_failure() const { return __atomic_load_n(&g_submit_failure_line, __ATOMIC_RELAXED); }

// ---- counts of a submit left running ----------------------------------------------------------------------------------------------------------------------
VenusQueryReadback* VenusDevice::query_readback(VenusSlot& slot) {
  VenusQueryReadback*& readback = slot.readback;
  if (readback) return readback;
  void* memory = allocator_.allocate_aligned(sizeof(VenusQueryReadback), alignof(VenusQueryReadback));
  if (!memory) [[unlikely]] return nullptr;
  readback = new (memory) VenusQueryReadback(allocator_);
  return readback;
}

void VenusDevice::finish_readback_locked(VenusSlot& slot, bool counted) {
  VenusQueryReadback* readback = slot.readback;
  if (!readback || !readback->commands) return;
  VenusCommands* c = readback->commands;
  readback->commands = nullptr;
  if (counted) (void)count_queries(*this, slot, readback->used, readback->queries, readback->segments, *c, readback->copied);
  c->set_results_pending(false);   // (whoever asks for a count, or gives the command buffer back, waited for this: VenusCommands::await_results)
}

void VenusDevice::drop_query_readback() {
  for (UniquePointer<VenusSlot>& slot : slots_.view()) {
    if (!slot->readback) continue;
    slot->readback->~VenusQueryReadback();
    allocator_.deallocate(slot->readback);
    slot->readback = nullptr;
  }
}

}  // namespace graphics
