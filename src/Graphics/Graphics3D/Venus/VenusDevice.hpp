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

// The kernel's 3D device on the host's Vulkan driver (docs/Venus.md, "The kernel's device"): IGraphicsDevice over the kernel's own Vulkan (KernelVulkan.h,
// VenusContext), the device QEMU's virtio-gpu offers with venus=on. Everything that draws through IGraphicsDevice - the Direct3D layer, OpenGL and WebGL, the
// desktop, the Vulkan driver's Direct3D backend - runs on the host's GPU through it, as it does through VirglDevice on virglrenderer's OpenGL.
//
// How it maps the interface:
//  - Buffers are host-visible memory the kernel maps (IBuffer::map is that memory); images are device-local optimal images, always in the GENERAL layout, filled
//    and read through a staging buffer by copies on the queue. CPU transfers are 0xAARRGGBB words (WidePixels.hpp's Vec4s for the wide formats), rows top first,
//    which is how Vulkan keeps an image: there are no flips anywhere.
//  - Shader modules keep their TGSI text; a pipeline compiles it to SPIR-V (TgsiSpirv.hpp) with what the pipeline and the bound views say, and keeps a variant for
//    each binding shape it meets (the value types of the bound textures and storage images, the topology).
//  - Constants (IGraphicsDevice's push block, with the samplers' comparison rows at 256) are a uniform buffer: each draw's block goes into a per-submit ring, bound
//    with a dynamic offset. Textures, storage buffers and images are descriptor sets of the pipeline's layout, made once per binding shape and reused.
//  - A command buffer (VenusCommands, VenusSubmit.cpp) writes the host's commands as it is recorded: every ICommandBuffer call is turned into Vulkan commands of
//    a Vulkan command buffer the recording has for itself (a slot: VenusSlot), with no list of the commands kept and no second pass over them. submit() ends that
//    command buffer and gives it to the queue; a caller that waits for it (submit_finish) sees its results when it returns, and one that lets it go on
//    (ICommandBuffer::defer_completion) records the next meanwhile.
//  - present() copies the image into host-visible memory that the virtio-gpu shows where it is (IGraphicsProcessingUnit::show_host_pixels: a blob scanout), or,
//    where that cannot be, into the virtio-gpu's own 2D screen (VirtioGpu::blit + present), which every monitor layout and the console already use.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "GpuScheduler/GpuTypes.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Graphics/Graphics3D/Venus/VenusContext.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware {
class IGraphicsProcessingUnit;
}

namespace graphics {

using venus::VenusCaps;
using venus::VenusContext;
using venus::vk_struct;

class VenusBuffer;
class VenusImage;
class VenusShaderModule;
class VenusPipeline;
class VenusCommands;
struct VenusQueryReadback;
struct VenusSlot;

// A host-visible allocation the device maps (buffers, the staging buffer, the constant ring).
struct VenusMemory {
  VkDeviceMemory memory = nullptr;
  VkBuffer buffer = nullptr;
  uint64_t size = 0;
  uint8_t* map = nullptr;
};

class VenusDevice final : public IGraphicsDevice {
 public:
  static constexpr uint64_t kStageBlockBytes = 2u << 20;   // the most stage_write() takes at once
  // `screen` shows presented images (the virtio-gpu's own 2D screen); `account`, when given, is told of the memory the device's objects take and give back (the
  // virtio-gpu's video memory figure), with `account_context`.
  using MemoryAccount = void (*)(void* context, int64_t bytes);
  VenusDevice(allocators::IAllocator& allocator, hardware::IGraphicsProcessingUnit& screen, MemoryAccount account = nullptr, void* account_context = nullptr);
  ~VenusDevice();
  VenusDevice(const VenusDevice&) = delete;
  VenusDevice& operator=(const VenusDevice&) = delete;

  // Opens the host's device and makes what every submit uses. False: there is no Venus (or the host's device lacks what the device needs); nothing stays made.
  [[nodiscard]] bool initialize();

  DeviceInfo info() const override;
  uint32_t format_caps(Format format) const override;
  uint32_t max_image_dimension() const override;
  IBuffer* create_buffer(uint64_t size, uint32_t usage) override;
  void destroy_buffer(IBuffer* buffer) override;
  IImage* create_image(const ImageDesc& desc) override;
  void destroy_image(IImage* image) override;
  IShaderModule* create_shader_module(const ShaderModuleDesc& desc) override;
  void destroy_shader_module(IShaderModule* module) override;
  IPipeline* create_graphics_pipeline(const GraphicsPipelineDesc& desc) override;
  IPipeline* create_compute_pipeline(const IShaderModule* shader) override;
  void destroy_pipeline(IPipeline* pipeline) override;
  ICommandBuffer* create_command_buffer() override;
  void destroy_command_buffer(ICommandBuffer* commands) override;
  void free_commands(VenusCommands* commands);
  void interrupt_clock() override { __atomic_store_n(&clock_interrupted_, true, __ATOMIC_RELEASE); }
  // (a command buffer nobody uses any more: kept for the next create_command_buffer, or let go of)
  void recycle_commands(VenusCommands* c);
  bool submit(ICommandBuffer* commands) override;
  bool submit_start(ICommandBuffer* commands) override;
  bool submit_finish(ICommandBuffer* commands) override;
  uint32_t last_submit_failure() const override;   // (the line of VenusSubmit.cpp where the last submit that failed gave up; 0: none, or the host refused it)
  bool present(IImage* image) override;
  bool presents_alongside() const override { return present_cb_ != nullptr; }
  bool buffers_in_place() const override { return true; }      // (host-coherent memory: VenusBuffer::unmap)

  // What this host's Vulkan device lacks for the device to behave as virgl does, beyond what info() shows (features it reports but would refuse, or approximate,
  // in some of their uses): bits of ParityGap, 0 when nothing. RenderNode's AUTO choice keeps virgl while any is set.
  enum ParityGap : uint32_t {
    kGapNullDescriptor = 1u << 0,     // robustness2 nullDescriptor: unbound units, buffers and images read zero
    kGapProvokingLast = 1u << 1,      // VK_EXT_provoking_vertex last-vertex mode: GL's flat varyings
    kGapDepthBiasFloat = 1u << 2,     // VK_EXT_depth_bias_control's float representation: Direct3D's bias of normalised depth formats
    kGapSampleLocations = 1u << 3,    // VK_EXT_sample_locations for every offered sample count: rasterization without multisampling on multisampled targets
    kGapCustomBorder = 1u << 4,       // VK_EXT_custom_border_color: border colours other than the three built-in ones
    kGapDivisor = 1u << 5,            // VK_EXT_vertex_attribute_divisor with zero divisors: instance step rates
    kGapDepthClamp = 1u << 6,         // depthClamp: pipelines without depth clipping
  };
  uint32_t parity_gaps() const;

  // Whether the device offers coarse shading (its pipelines then have the rate as dynamic state, and may draw with a shading-rate attachment).
  bool offers_shading_rate() const { return (info().features2 & kFeature2ShadingRate) != 0; }

  // ---- for the device's objects ----
  VenusContext& context() { return ctx_; }
  const TcosKernelVulkan& vk() const { return ctx_.vk(); }
  VkDevice device() const { return ctx_.device(); }
  allocators::IAllocator& allocator() { return allocator_; }
  // Host-visible memory of `size` bytes as a buffer of `usage` (mapped; zeroed). False when the host is out of memory or the window is full.
  // `gpu_only`: the GPU's own memory, which is not mapped (kBufferGpuOnly; its contents are undefined); else memory of the host's, mapped and zeroed.
  [[nodiscard]] bool make_memory(uint64_t size, VkBufferUsageFlags usage, VenusMemory* out, bool gpu_only = false);
  void free_memory(VenusMemory* m);
  // One-off work on the queue (copies to and from images): records with `record`, submits, waits. False if anything failed.
  template <class F>
  bool run_once(F&& record) {
    if (!begin_once()) return false;
    record(once_);
    return end_once();
  }
  // The staging buffer, at least `size` bytes (it grows; the old one goes). nullptr when memory ran out. Only with staging_lock() held, from filling it to reading
  // it back: images are written and read, and frames presented, from several threads, and each of them stages through this one buffer.
  VenusMemory* staging(uint64_t size);
  kernel::Mutex& staging_lock() { return staging_lock_; }   // (taken before the queue's lock, never while holding it)
  // The format the host keeps an image of `format` in (VK_FORMAT_UNDEFINED: the device does not take it), and whether the CPU swaps R and B for it.
  VkFormat vk_format(Format format, bool storage, bool* swap_rb) const;
  bool format_supports(VkFormat f, VkFormatFeatureFlags features) const;
  // Whether images of a 96-bit format are kept as 128-bit ones (the host has no optimal images of it).
  bool widened_96(Format f) const;
  // A buffer of zeros as large as a bound constant buffer may be: what an unbound bound constant buffer reads (Direct3D's zeros).
  VkBuffer zero_constant_buffer() const { return zero_constant_.buffer; }
  // Pipelines, descriptor sets (a new pool; the newest one, nullptr before the first)
  VkDescriptorPool descriptor_pool();
  VkDescriptorPool descriptor_pool_current();
  // What a recording draws its constant blocks from: memory of its slot in chunks of kRingChunkBytes, made as recordings need them and kept with the slot.
  // ring_chunk(): chunk `index` of the slot (made if it is the next one); nullptr past kRingChunks, or when it cannot be made - the recording then runs
  // what it has (VenusCommands::flush_midway) and starts over at chunk 0.
  static constexpr uint64_t kRingChunkBytes = 8u << 20;   // (a constant block is kVenusConstantRows rows, ~15.6 KiB: some 500 draws that change their constants)
  static constexpr uint32_t kRingChunks = 8;
  VenusMemory* ring_chunk(VenusSlot& slot, uint32_t index);
  // The query pools (made on first use; every submit resets the ones it uses): occlusion, pipeline statistics (all eleven), transform feedback streams,
  // timestamps. kQuerySegments segments of each a submit.
  static constexpr uint32_t kQuerySegments = 4096, kTimestamps = 512, kStreamOutputCounters = 4096;   // (counter slots: one per binding and one per draw that writes it)
  enum QueryPoolKind : uint32_t { kPoolOcclusion, kPoolStatistics, kPoolStreams, kPoolTimestamps, kPoolKinds };
  VkQueryPool query_pool_of(VenusSlot& slot, QueryPoolKind kind);   // (a slot's pool: the recording's that has the slot)
  // Where a submit's query results go without a question to the host: the submit's last commands copy its pools' results into host-visible memory of its
  // slot (vkCmdCopyQueryPoolResults), which the kernel reads once the submit has run. A question (vkGetQueryPoolResults) is a round trip through the host's
  // ring, behind every command stream already sent: a game's occlusion queries cost a tenth of a millisecond each that way. 64-bit values, each kind's at
  // its own offset. query_results(): the slot's memory, made on first use; nullptr when it cannot be made (the caller asks the host).
  static constexpr uint32_t kQueryResultWords[kPoolKinds] = {1, kPipelineStatisticCount, 2, 1};   // (64-bit words a query, by kind)
  static constexpr uint64_t query_results_offset(QueryPoolKind kind) {
    uint64_t at = 0;
    for (uint32_t k = 0; k < kind; ++k) at += uint64_t{k == kPoolTimestamps ? kTimestamps : kQuerySegments} * kQueryResultWords[k] * 8;
    return at;
  }
  static constexpr uint64_t kQueryResultBytes = uint64_t{kQuerySegments} * (1 + kPipelineStatisticCount + 2) * 8 + uint64_t{kTimestamps} * 8;
  VenusMemory* query_results(VenusSlot& slot);
  ConstByteView query_results_of(const VenusSlot& slot) const;
  // The counters of stream output bindings (host-visible: the recording writes each binding's start, the GPU where it got to): the slot's, made on first use.
  VenusMemory* stream_output_counters(VenusSlot& slot);
  // The pipeline of a colour resolve to the least or greatest sample (a full-screen triangle whose fragment shader fetches every sample), for a target format and a
  // sample count; made once each. nullptr when it cannot be made.
  VenusPipeline* extreme_resolve_pipeline(VkFormat target, uint32_t samples, bool greatest);
  // A single-sampled colour image of `format` and `extent` a resolve goes through when the destination's format differs. Kept until the device goes (a
  // recording not yet submitted may name it), kResolveScratches of them at most: nullptr past that, or when it cannot be made.
  static constexpr uint32_t kResolveScratches = 16;
  VenusImage* resolve_scratch(Format format, Extent2D extent);
  // The fragment shading rate attachment a rendering reads (kFeature2ShadingRate): an R8_UINT image of the host's texel size that covers the largest target, which
  // a recording fills from the Direct3D layer's shading-rate image (tiles of kShadingRateTileSize) before each rendering that reads it. Made on first use, and
  // moved to the GENERAL layout by a submit of its own; nullptr when it cannot be made.
  struct RateAttachment {
    VkImage image = nullptr;
    VkDeviceMemory memory = nullptr;
    VkImageView view = nullptr;
    uint32_t width = 0, height = 0;
  };
  const RateAttachment* rate_attachment();
  bool clock_interrupted() const { return __atomic_load_n(&clock_interrupted_, __ATOMIC_ACQUIRE); }
  void clear_clock_interrupted() { __atomic_store_n(&clock_interrupted_, false, __ATOMIC_RELEASE); }
  // Slots. A slot is what a recording has for itself from its first command until the GPU is through with it: its Vulkan command buffer (and a second one for
  // what must run ahead of it: the staged writes and the resets of its query pools), its fence, its chunks of constant blocks, its query pools and the memory
  // their results are copied to, its stream output counters, the buffer views it made and the pipelines whose descriptor sets it wrote (a pipeline's sets are
  // marked with the slot that uses them). A slot is free, a recording's (from acquire_slot), or pending (submitted and left running: finish_slot).
  //
  // kSubmitSlots submits may be pending at a time: acquire_slot waits for the oldest of them when there are that many, so the next recording is written while
  // the ones before run on the host. Recordings that are open at the same time (each thread's, each client's) have a slot each, kMaxSlots at most. Everything
  // else that takes the queue (lock_queue: image transfers, destroys, a count asked of a command buffer) waits for all that is pending first; a buffer's
  // memory waits for the last submit that uses the buffer alone (settle_through: VenusBuffer::map).
  static constexpr uint32_t kSubmitSlots = 4;
  static constexpr uint32_t kMaxSlots = 32;
  // A slot for a recording, its command buffer begun. nullptr when none can be had (kMaxSlots recordings are open, or the host is out of memory).
  [[nodiscard]] VenusSlot* acquire_slot();
  // The slot's command buffer begun again, for a recording that goes on after it ran what it had (finish_slot without leave_running). False: the host refused.
  [[nodiscard]] bool rebegin_slot(VenusSlot& slot);
  // A recording's slot back, with whatever its command buffer holds dropped (the recording was given up, or its submit has been waited for).
  void release_slot(VenusSlot& slot);
  // Submits a recording's slot, in two steps so that the recording marks its buffers with the submit's number in between: lock_submit() takes the queue's
  // lock and gives the number; finish_slot() ends the command buffer, puts the staged writes and the resets of query pools [reset_from[k], reset_to[k]) ahead
  // of it, submits and lets go of the lock. With `leave_running` the submit is not waited for and the slot is pending: the device's from then on (settled when
  // somebody waits for it). Otherwise the submit and all before it are waited for, and the slot stays the recording's (release_slot, or rebegin_slot).
  // False: the host refused, or the wait failed - nothing is pending of it either way.
  [[nodiscard]] uint64_t lock_submit();
  [[nodiscard]] bool finish_slot(VenusSlot& slot, const uint32_t (&reset_from)[kPoolKinds], const uint32_t (&reset_to)[kPoolKinds], bool leave_running);
  // The queue's lock; taking it first waits for every submit left running and lets go of what they used.
  void set_deferred_work_sink(gpusched::IDeferredWork* sink) override { __atomic_store_n(&deferred_sink_, sink, __ATOMIC_RELEASE); }
  bool lock_queue();
  void unlock_queue();
  // A number no recording had before (VenusCommands marks the pipelines and buffers it uses with its own).
  uint64_t new_note_stamp() { return __atomic_add_fetch(&note_stamps_, 1, __ATOMIC_RELAXED); }
  // A wait for every pending submit up to number `serial` (submits are numbered as they are submitted).
  void settle_through(uint64_t serial);
  // Waits, without the queue's lock, until submit `serial`'s commands have run on the host: what the caller of a waited-for submit does (submit_finish), with
  // nobody kept out of the device meanwhile. False when the host does not get there in 20 s (the device is lost).
  [[nodiscard]] bool wait_submit_ran(uint64_t serial, uint64_t client);
  // Every pending submit up to `serial` waited for and let go of (its counts are in its command buffer then).
  void settle_submit(uint64_t serial);
  // Submit `serial`'s commands have run on the host (0: none was meant).
  bool submit_ran(uint64_t serial) const { return serial == 0 || serial <= __atomic_load_n(&done_serial_, __ATOMIC_ACQUIRE) || executed(serial); }
  // A write of `buffer` that must not wait for the submits still running that use it (VenusBuffer::write). False when the staging memory cannot take it.
  [[nodiscard]] bool stage_write(VenusBuffer& buffer, uint64_t offset, ConstByteView bytes);
  // The same for texels written to an image (VenusImage's whole-subresource writes): `region` as for a copy from a buffer that holds `texels` from its start.
  [[nodiscard]] bool stage_image_write(VkImage image, const VkBufferImageCopy& region, ConstByteView texels);
  uint32_t take_deferred_submit_failure() override { return 0; }   // (a submit says what it found when it is called: nothing is found out later)
  // Waits for the submits left running: before the CPU reads or writes memory the GPU may be using, or something it uses goes.
  void settle() {
    lock_queue();
    unlock_queue();
  }
  // What a recording made for itself and its submit, left running, may still be using: the slot's, let go of when the submit has been waited for.
  [[nodiscard]] bool retire_view(VenusSlot& slot, VkBufferView view);
  [[nodiscard]] bool retire_sets(VenusSlot& slot, VenusPipeline* pipeline);
  void drop_retired(VenusSlot& slot);   // (what was handed over and is not needed after all: the lists emptied, nothing destroyed)
  // Where the queries of a recording wait to be counted when its submit is left running (the slot's; made on first use). nullptr when memory ran out.
  VenusQueryReadback* query_readback(VenusSlot& slot);
  // The lock of the pipelines' variants and descriptor sets and of the descriptor pools: recordings on several threads draw with the same pipelines.
  kernel::Mutex& pipeline_lock() { return pipeline_lock_; }
  // The epoch of the descriptor sets the pipelines keep (VenusPipeline::set_for): a set written in an earlier one is not looked up, since a view it names
  // may be gone and its handle another view's. An image that destroys its views moves it on.
  uint64_t set_epoch() const { return __atomic_load_n(&set_epoch_, __ATOMIC_ACQUIRE); }
  void views_destroyed() { __atomic_add_fetch(&set_epoch_, 1, __ATOMIC_RELEASE); }
  // The lock of what the device's objects make once and keep, which recordings on several threads look up: an image's views, the samplers.
  kernel::Mutex& objects_lock() { return objects_lock_; }
  // Sparse memory bound and unbound on the queue (VenusImage::set_residency), and waited for. False if the host refused it.
  bool bind_sparse(const VkBindSparseInfo& info);
  uint32_t uniform_alignment() const { return uniform_alignment_; }
  VkSampler sampler_for(const SamplerDesc& s, bool integer_texture);
  void add_video_memory(int64_t bytes);
  // A line of diagnostics (why a shader or a pipeline was refused): the kernel's log (tcos_kvk_trace).
  static void trace(StringView what, uint32_t line, StringView message);

 private:
  friend class VenusCommands;
  bool begin_once();
  bool end_once();
  bool wait_fence(VkFence fence);
  void settle_locked();              // (every pending submit, the oldest first)
  void settle_slot_locked(VenusSlot& slot, bool through = false);   // (`through`: a later submit's fence was waited for, so this one needs no wait)
  VenusSlot* oldest_pending_locked(uint64_t up_to = ~uint64_t{0});   // (the pending slot of the lowest number at or below `up_to`; nullptr: none)
  VenusSlot* make_slot_locked();   // (another slot, free; nullptr when there are kMaxSlots or the host refuses)
  void slot_done_locked(VenusSlot& slot);   // (the GPU is through with what the slot submitted: its command buffers reset, what it retired let go of)
  void copy_staged(VkCommandBuffer cb, uint64_t serial);
  void record_staged_locked(VkCommandBuffer cb);
  void release_staged_locked(uint64_t serial);
  // Which submits the host's GPU is through with, without asking the host. A question about a fence is a round trip through the host's ring, and a game's
  // few thousand submits a second each cost one. So every submit ends by writing its number into a word of memory the host and the kernel share
  // (feedback_, as Mesa's Venus driver does for its fences), and the kernel reads the word. `executed`: the submit's commands have run - what they wrote can
  // be read. `completed`: the submit AFTER it has run its commands, so the queue is done with this one for certain - its command buffer and fence may be
  // reset and what it used let go of (a command buffer whose last command has run may still be pending for a moment, and a fence reset before the host
  // signals it would read signalled at its next use). A device that is lost never writes the word: the waits fall back to the fence, which times out.
  bool executed(uint64_t serial) const { return static_cast<int32_t>(feedback_word() - static_cast<uint32_t>(serial)) >= 0; }
  bool completed(uint64_t serial) const { return executed(serial + 1); }
  uint32_t feedback_word() const;
  // The counts of a submit left running into its command buffer (`counted`: it ran - else it has none), after the wait; the pools are not reset before.
  void finish_readback_locked(VenusSlot& slot, bool counted);
  void drop_query_readback();

  allocators::IAllocator& allocator_;
  hardware::IGraphicsProcessingUnit& screen_;
  MemoryAccount account_;
  void* account_context_;
  VenusContext ctx_;
  VkCommandPool pool_ = nullptr;
  VkCommandBuffer once_ = nullptr;     // run_once's command buffer
  VkFence fence_ = nullptr;            // run_once's and bind_sparse's
  VenusMemory staging_;
  List<VkDescriptorPool> pools_;
  struct CachedSampler {
    SamplerDesc desc;
    bool integer = false;
    VkSampler sampler = nullptr;
  };
  List<CachedSampler> samplers_;
  struct ResolvePipeline {
    VkFormat target = VK_FORMAT_UNDEFINED;
    uint32_t samples = 0;
    bool greatest = false;
    VenusShaderModule* vs = nullptr;
    VenusShaderModule* fs = nullptr;
    VenusPipeline* pipeline = nullptr;
  };
  List<ResolvePipeline> resolve_pipelines_;
  List<VenusImage*> resolve_scratches_;
  kernel::Mutex scratch_lock_;        // what recordings make once for all of them: the resolve pipelines and scratch images, the rate attachment (never taken
                                      // with the queue's lock held: making them takes that)
  uint64_t set_epoch_ = 1;
  kernel::Mutex pipeline_lock_;       // pipeline_lock() (taken after the queue's lock, never before it)
  kernel::Mutex objects_lock_;        // objects_lock() (a leaf: nothing is taken while it is held)
  RateAttachment rate_attachment_;
  uint64_t accounted_rate_ = 0;
  void free_rate_attachment();
  uint32_t uniform_alignment_ = 256;
  uint32_t max_image_dimension_ = 4096;
  uint32_t sample_counts_ = 0;
  bool shading_rate_usable_ = false;   // (the host's coarse shading with its R8_UINT attachment, whatever its largest coarse pixel)
  // What present() reads a frame back with: a command pool, command buffer, fence and staging buffer of its own, so that it neither waits for a submit another
  // caller left running nor keeps the queue while the GPU copies (present_cb_ nullptr: they could not be made, and present() goes through run_once as before).
  bool present_alongside(VenusImage& v);
  kernel::Mutex present_lock_;        // one present at a time (taken before the queue's lock)
  VkCommandPool present_pool_ = nullptr;
  VkCommandBuffer present_cb_ = nullptr;
  VkFence present_fence_ = nullptr;
  VenusMemory present_staging_;
  kernel::Mutex staging_lock_;        // staging_ and what is in it
  // Buffer memory that destroy_buffer gave back, kept (mapped) for a later create_buffer of the same size. Freeing a blob unmaps it, and QEMU (9.2 to at least
  // 10.0) holds back every virtio-gpu command until its RCU thread has let go of the mapping: 50 to 100 ms an unmap, so a program that makes and drops buffers
  // (Direct3D's conformance scenes: 225 of them on the way to the desktop) would wait for the host most of the time. Blocks up to kSpareBufferMax are a power of
  // two of bytes, so that the sizes meet; the most recently given back is taken first (its lines are still in the cache). As many as a program drops at once
  // are kept: Chrome destroys some sixty constant and vertex buffers of 4 KiB in one call when a video starts, and with room for 32 the rest were unmapped one
  // after the other, the desktop and every program's sound waiting for them (0.3 to 0.7 s).
  static constexpr uint32_t kSpareBuffers = 256;
  static constexpr uint64_t kSpareBufferMax = uint64_t{1} << 20;     // the largest block kept
  static constexpr uint64_t kSpareBufferBytes = uint64_t{16} << 20;  // all blocks kept, together
  static uint64_t buffer_block_bytes(uint64_t room);   // the memory create_buffer makes for `room` bytes
  [[nodiscard]] bool take_spare_buffer(uint64_t bytes, VenusMemory* out);
  [[nodiscard]] bool keep_spare_buffer(const VenusMemory& m);   // (false: not kept - too large, or no room - and the caller frees it)
  kernel::Mutex spare_buffer_lock_;   // the three below
  VenusMemory spare_buffers_[kSpareBuffers];
  uint32_t spare_buffer_count_ = 0;
  uint64_t spare_buffer_bytes_ = 0;
  kernel::Mutex queue_lock_;          // the queue, run_once's command buffer, the slots' states and the device's memory window
  List<UniquePointer<VenusSlot>> slots_;         // (made as recordings need them, kMaxSlots at most, and kept; under the queue's lock)
  VenusMemory feedback_;                         // its first word: the number of the last submit whose commands have run (written by the GPU)
  VenusMemory zero_constant_;                    // (kFeature3BoundConstantBuffers: unbound slots read it)
  uint64_t last_submitted_ = 0;                  // the number of the last submit the host was given (under the queue's lock)
  uint64_t note_stamps_ = 0;
  uint64_t submit_serial_ = 0, done_serial_ = 0; // the last submit's number, and the last one known to be through (read without the lock: atomic)
  gpusched::IDeferredWork* deferred_sink_ = nullptr;   // (set_deferred_work_sink: told how long whoever settles it waited)
  // Command buffers given back (destroy_command_buffer), kept for the next create_command_buffer: a client makes one for every flush, and a command buffer's
  // state is some tens of kilobytes that would be allocated and let go of each time.
  static constexpr uint32_t kSpareCommands = 4;
  kernel::Mutex spare_lock_;                     // the spare command buffers
  // Buffer writes that wait to be copied in (stage_write), oldest first, and the staging memory their bytes are in: blocks filled from the start, a block
  // used again when no write in it waits and the last submit that copied from it has run.
  static constexpr uint32_t kStageBlocks = 16;
  struct StageBlock {
    VenusMemory memory;
    uint64_t filled = 0;
    uint32_t waiting = 0;     // writes in it not yet copied in
    uint64_t serial = 0;      // the last submit that copies from it (0: none, or waited for)
  };
  struct StagedWrite {
    VenusBuffer* buffer = nullptr;   // the buffer written, or
    VkImage image = nullptr;         // the image (in the general layout, as all are), with `region` (its buffer offset is `from`)
    VkBufferImageCopy region{};
    uint32_t block = 0;
    uint64_t from = 0, to = 0, size = 0;
  };
  kernel::Mutex staged_lock_;
  StageBlock stage_blocks_[kStageBlocks];
  uint32_t stage_block_ = kStageBlocks;          // the block being filled
  List<StagedWrite> staged_;
  bool flush_staged_locked();
  bool staged_pending() { kernel::ScopedMutex g(staged_lock_); return staged_.count() != 0; }
  [[nodiscard]] bool stage_bytes(ConstByteView bytes, StagedWrite w);
  List<VenusCommands*> spare_commands_;
  bool clock_interrupted_ = false;
  bool initialized_ = false;
};

// What the Venus device did since the boot, for the measurements of a run (the autorun's report): the draws and dispatches it wrote, the descriptor sets
// it wrote for them and the descriptors in those, the sets it bound, the constant blocks it copied, the submits (and those that ran what was recorded in the
// middle of a recording), and how often a recording waited for the oldest pending submit before it could start.
struct VenusWorkCounts {
  enum : uint32_t { kDraws, kSetsWritten, kDescriptorsWritten, kSetsBound, kConstantBlocks, kSetsReused, kSubmits, kMidwayFlushes, kSlotWaits, kFenceWaits, kCount };
  uint64_t counts[kCount] = {};
};
VenusWorkCounts venus_work_counts();
void venus_count(uint32_t which, uint64_t n);

}  // namespace graphics
