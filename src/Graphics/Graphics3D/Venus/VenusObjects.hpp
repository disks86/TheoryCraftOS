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

// The Venus device's objects (VenusDevice.hpp): buffers, images, shader modules, pipelines and the slots of recordings (the command buffers themselves are
// VenusSubmit.cpp's). Destructors are not virtual: the device destroys
// each through its own type (destroy_buffer casts to VenusBuffer, and so on).
#pragma once
#include "Graphics/Graphics3D/Venus/TgsiSpirv.hpp"
#include "Graphics/Graphics3D/Venus/TgsiText.hpp"
#include "Graphics/Graphics3D/Venus/VenusDevice.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace graphics {

class VenusBuffer final : public IBuffer {
 public:
  VenusBuffer(VenusDevice& device, uint64_t size) : device_(device), size_(size) {}
  uint64_t size() const override { return size_; }
  ByteView map() override;
  void unmap() override {}   // (host-coherent memory: the GPU sees what was written)
  // (written in place when no submit still running uses it; else the bytes wait in the device's staging memory and the next submit copies them in first:
  // VenusDevice::stage_write)
  bool write(uint64_t offset, ConstByteView bytes, bool whole) override;
  bool read_back() override;   // (waits for a submit still running: the device makes the GPU's writes visible to the host when it ends)
  VkBuffer buffer() const { return memory_.buffer; }
  uint64_t room() const { return memory_.size; }   // (the memory behind it: a stream output buffer's is a word more than size())
  // The last submit that reads or writes it (its number: VenusDevice::recording_serial); the CPU's view waits for that one.
  void used_by(uint64_t serial) { __atomic_store_n(&used_serial_, serial, __ATOMIC_RELEASE); }
  uint64_t used_serial() const { return __atomic_load_n(&used_serial_, __ATOMIC_ACQUIRE); }
  // Writes of it that wait in the device's staging memory (VenusDevice::stage_write; counted under the device's lock of them, read by anyone).
  uint32_t staged_writes() const { return __atomic_load_n(&staged_writes_, __ATOMIC_ACQUIRE); }
  void add_staged_writes(int32_t n) { __atomic_fetch_add(&staged_writes_, static_cast<uint32_t>(n), __ATOMIC_ACQ_REL); }
  // The recording that noted the buffer last (VenusCommands::note_buffer: a recording keeps the buffers it uses, to mark them with its submit's number).
  // Read and written by recordings on several threads: a stamp that is another recording's only makes the buffer be noted again.
  uint64_t noted_by() const { return __atomic_load_n(&noted_by_, __ATOMIC_RELAXED); }
  void set_noted_by(uint64_t stamp) { __atomic_store_n(&noted_by_, stamp, __ATOMIC_RELAXED); }

 private:
  friend class VenusDevice;
  VenusDevice& device_;
  uint64_t size_;
  uint64_t used_serial_ = 0;
  uint64_t noted_by_ = 0;
  uint32_t staged_writes_ = 0;
  VenusMemory memory_;
};

class VenusImage final : public IImage {
 public:
  VenusImage(VenusDevice& device, const ImageDesc& desc);
  ~VenusImage();
  bool create();

  Extent2D extent() const override { return desc_.extent; }
  Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override;
  bool write_pixels(ArrayView<const uint32_t> pixels) override;
  bool write_rect(const Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch) override;
  bool read_pixels_float(ArrayView<Vec4> out) override;
  bool write_pixels_float(ArrayView<const Vec4> pixels) override;
  uint32_t layer_count() const override { return layers_; }
  bool write_layer_pixels(uint32_t layer, ArrayView<const uint32_t> pixels) override;
  bool read_layer_pixels(uint32_t layer, ArrayView<uint32_t> out) override;
  bool write_layer_pixels_float(uint32_t layer, ArrayView<const Vec4> pixels) override;
  bool read_layer_pixels_float(uint32_t layer, ArrayView<Vec4> out) override;
  uint32_t mip_levels() const override { return desc_.mip_levels; }
  bool write_mip_pixels(uint32_t level, ArrayView<const uint32_t> pixels) override;
  bool read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) override;
  bool write_compressed(uint32_t level, uint32_t layer, ConstByteView blocks) override;
  bool write_subresource(uint32_t level, uint32_t layer, ArrayView<const uint32_t> pixels) override;
  bool write_subresources(uint32_t level, uint32_t first_layer, uint32_t count, ArrayView<const uint32_t> pixels) override;
  bool takes_packed_texels() const override { return is_packed32_format(desc_.format); }
  bool write_subresources_packed(uint32_t level, uint32_t first_layer, uint32_t count, ConstByteView texels) override;
  bool read_subresource(uint32_t level, uint32_t layer, ArrayView<uint32_t> out) override;
  bool write_subresource_float(uint32_t level, uint32_t layer, ArrayView<const Vec4> pixels) override;
  bool read_subresource_float(uint32_t level, uint32_t layer, ArrayView<Vec4> out) override;
  bool generate_mipmaps() override;
  bool read_depth_subresource(uint32_t level, uint32_t layer, ArrayView<float> depth, ArrayView<uint8_t> stencil) override;
  bool write_depth_subresource(uint32_t level, uint32_t layer, ArrayView<const float> depth, ArrayView<const uint8_t> stencil) override;
  bool copy_subresource(IImage& source, uint32_t level, uint32_t layer, uint32_t source_level, uint32_t source_layer, uint32_t planes) override;
  // (two colour images of one sample in the same host format, with red and blue the same way round in both: the host copies texels as they are)
  bool copies_from(const IImage& source) const override {
    const VenusImage& s = static_cast<const VenusImage&>(source);   // (the device's own: the caller's images are all of one device)
    return &s != this && &s.device_ == &device_ && format_ == s.format_ && swap_rb_ == s.swap_rb_ && desc_.samples <= 1 && s.desc_.samples <= 1 &&
           desc_.format != Format::D32Float && !desc_.stencil && desc_.kind != TextureKind::Texture3D && s.desc_.kind != TextureKind::Texture3D;
  }
  // Residency (kFeature2TileResidency): the image becomes a sparse one of the host's standard block shape the first time, whose blocks - the tiles - and per-slice
  // mip tails - the packed levels - are bound where `r` says they are mapped and left unbound elsewhere, so that the shaders' sparse lookups report what Direct3D's
  // residency feedback does and unbound texels read zero. The contents of the tiles bound anew are what the next writes give (the memory manager uploads after it).
  bool set_residency(const ImageResidency& r) override;

  const ImageDesc& desc() const { return desc_; }
  VkImage image() const { return image_; }
  VkFormat vk_format() const { return format_; }
  VkImageAspectFlags aspect() const { return aspect_; }
  bool swaps_rb() const { return swap_rb_; }
  uint32_t level_layers(uint32_t level) const;
  VkImageView sampled_view(const TextureView& view, bool stencil);
  VkImageView whole_view(bool stencil);
  VkImageView storage_view(uint32_t level, uint32_t first_layer, uint32_t layer_count, VkFormat format);
  VkImageView target_view(uint32_t level, uint32_t first_layer, uint32_t layer_count);
  // Copies one level of one layer between the image and the device's staging buffer (rows of `row_texels`).
  bool copy(bool to_image, uint32_t level, uint32_t layer, uint32_t row_texels, uint32_t layer_count = 1);
  VkBufferImageCopy copy_region(uint32_t level, uint32_t layer, uint32_t row_texels, uint32_t layer_count) const;

 private:
  uint32_t stage(ArrayView<const uint32_t> pixels);
  // The words of `count` layers of a level written behind the submits still running, without waiting for them (VenusDevice::stage_image_write): for an
  // image of 32-bit texels kept as the words are, or with red and blue exchanged. False: not such an image, or the device's staging memory is in use -
  // the caller writes the waiting way.
  bool write_behind(uint32_t level, uint32_t first_layer, uint32_t count, ArrayView<const uint32_t> pixels);
  bool unstage(ArrayView<uint32_t> out);
  bool stage_wide(ArrayView<const Vec4> pixels);
  bool unstage_wide(ArrayView<Vec4> out);
  bool transferable(uint32_t level, uint32_t layer, uint64_t count) const;
  // The planes of a depth image between the image and the staging buffer: the depth as 32-bit floats from offset 0, the stencil bytes from `stencil_offset`.
  bool depth_planes_ok(uint32_t level, uint32_t layer, uint64_t depth, uint64_t stencil) const;
  bool copy_planes(bool to_image, uint32_t level, uint32_t layer, bool depth, bool stencil, uint64_t stencil_offset);
  Format kept_format() const;
  bool make_image(bool sparse);   // (the VkImage, its memory - bound whole unless sparse - and its move to GENERAL, cleared to zero)
  bool make_sparse(const ImageResidency& r);
  bool bind_residency(const ImageResidency& r);
  // the sparse image's shape (make_sparse): the block in texels and its bytes, the first level of the mip tail, the tail's size, offset and stride of the layers
  bool sparse_ = false;
  VkExtent3D block_{};
  uint64_t block_bytes_ = 0;
  uint32_t tail_first_ = 0;
  uint64_t tail_size_ = 0, tail_offset_ = 0, tail_stride_ = 0;
  bool single_tail_ = false;

  struct View {
    TextureView v;
    bool stencil = false, storage = false;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageView view = nullptr;
  };
  struct Target {
    uint32_t level = 0, first = 0, count = 0;
    VkImageView view = nullptr;
  };
  VenusDevice& device_;
  ImageDesc desc_;
  VkImage image_ = nullptr;
  VkDeviceMemory memory_ = nullptr;
  VkFormat format_ = VK_FORMAT_UNDEFINED;
  VkImageAspectFlags aspect_ = VK_IMAGE_ASPECT_COLOR_BIT;
  uint32_t layers_ = 1;
  bool swap_rb_ = false;
  bool widened_ = false;   // (a 96-bit format kept as 128 bits)
  uint64_t accounted_ = 0;
  List<View> views_;
  List<Target> targets_;
};

// A shader module: its TGSI text (checked by the reader at creation) and what its description says; compiled to SPIR-V per pipeline variant.
class VenusShaderModule final : public IShaderModule {
 public:
  VenusShaderModule(allocators::IAllocator& allocator, const ShaderModuleDesc& desc) : desc_(desc), text_(allocator), program_(allocator), compiled_(allocator) {}
  ShaderStage stage() const override { return desc_.stage; }
  bool create();
  const ShaderModuleDesc& desc() const { return desc_; }
  const tgsi::Program& program() const { return program_; }
  StringView text() const { return StringView(text_.view()); }
  // The rows of the draw's constants its text declares (declared_constant_rows; ~0u: all of them).
  uint32_t constant_rows() const { return constant_rows_; }
  // Bit k: the text has an atomic operation on IMAGE[k] (found once, when the module is made).
  uint32_t image_atomics() const { return image_atomics_; }

  // The module compiled to SPIR-V for one set of options (`key`: every option, VenusPipeline::make's options_key). A module is a stage of many pipelines and of
  // each of their variants, most of which compile it the same way: what was compiled is kept with the module and found again by its options.
  struct Compiled {
    explicit Compiled(allocators::IAllocator& a) : key(a), result(a) {}
    ByteBuffer key;
    tgsi::CompileResult result;
  };
  // (nullptr: not compiled with these options yet. What it gives stays until the module goes.)
  const tgsi::CompileResult* compiled(ConstByteView key) const {
    kernel::ScopedMutex hold(compiled_lock_);
    for (const UniquePointer<Compiled>& c : compiled_.view())
      if (c->key.view().size() == key.size() && __builtin_memcmp(c->key.view().data(), key.data(), key.size()) == 0) return &c->result;
    return nullptr;
  }
  // (false without memory: `entry` stays the caller's)
  bool keep_compiled(UniquePointer<Compiled>& entry) const {
    kernel::ScopedMutex hold(compiled_lock_);
    return compiled_.push_back(static_cast<UniquePointer<Compiled>&&>(entry));
  }

 private:
  ShaderModuleDesc desc_;
  uint32_t constant_rows_ = ~0u;
  uint32_t image_atomics_ = 0;
  ByteBuffer text_;
  tgsi::Program program_;
  mutable kernel::Mutex compiled_lock_;   // (pipelines are made by the kernel's Direct3D and by the desktop's renderer, each on its own thread)
  mutable List<UniquePointer<Compiled>> compiled_;
};

// What a pipeline variant depends on besides the pipeline itself: the value types of the bound textures and storage images (a shader's sampled types must match
// the formats), the storage images' formats, the attachments' formats and samples (dynamic rendering bakes them in), the primitive topology and the patch's
// control points. (All of it 32-bit words or byte arrays of multiples of four: compared as bytes.)
struct VenusVariantKey {
  uint8_t unit_type[tgsi::kMaxUnits] = {};                                  // texture unit u's value type (tgsi::ValueType)
  uint8_t texel_type[tgsi::kMaxStages][tgsi::kMaxTexelViews] = {};          // each stage's typed buffer view SVIEW[16 + k]
  uint8_t image_format[tgsi::kMaxStages][tgsi::kMaxImages] = {};            // each stage's IMAGE[k] (tgsi::ImageFormat)
  uint32_t color_format[kMaxColorTargets] = {};
  uint32_t depth_format = 0;
  uint32_t samples = 1;
  uint32_t topology = 0;
  uint32_t patch_points = 0;
  uint32_t flags = 0;          // kVariant* below
  uint32_t unnormalized = 0;   // bit u: texture unit u's sampler takes coordinates in texels (kFeature2UnnormalizedCoordinates: the shader scales them)
  bool operator==(const VenusVariantKey& o) const { return __builtin_memcmp(this, &o, sizeof(*this)) == 0; }
};
static_assert(sizeof(VenusVariantKey) == tgsi::kMaxUnits + tgsi::kMaxStages * (tgsi::kMaxTexelViews + tgsi::kMaxImages) + 4 * (kMaxColorTargets + 6),
              "no padding: keys are compared as bytes");
// The constant block of a draw (a uniform buffer, bound with a dynamic offset): the push constants, the samplers' comparison rows from kSamplerCompareRegister, the
// rasterizer's row (kRasterizerRegister: the pass's samples) and after the rows every device fills (kDeviceConstantRegisters) the Venus device's system row (the view
// instance's id, viewport and layer offsets: kFeature2ViewInstancing).
constexpr uint32_t kVenusSystemRow = kDeviceConstantRegisters;
constexpr uint32_t kVenusConstantRows = kVenusSystemRow + 1;
static_assert(kVenusSystemRow != kRasterizerRegister && kVenusSystemRow >= kSamplerCompareRegister + kMaxTextureUnits, "the system row shares a row with the device's constants");
// VenusVariantKey::flags
constexpr uint32_t kVariantSampleLocations = 1u << 0;   // the sample positions set (kFeature2SamplePositions) are the rasterizer's: dynamic sample locations
constexpr uint32_t kVariantViewOffsets = 1u << 1;       // view instancing adds to the primitives' viewport and layer (kFeature2ViewInstancing): the last stage writes both

// One write of a descriptor set: what a set holds is its writes, in the order VenusCommands::bind_resources makes them.
// (No member has an initializer: bind_resources has room for the most writes a set can have and fills what the variant has - initializing all of it was
// some kilobytes written for every draw.)
struct VenusSetWrite {
  uint32_t binding;
  VkDescriptorType type;
  VkSampler sampler;
  VkImageView view;
  VkBuffer buffer;
  VkDeviceSize offset, range;
  VkBufferView texel;
  bool operator==(const VenusSetWrite& o) const {
    return binding == o.binding && type == o.type && sampler == o.sampler && view == o.view && buffer == o.buffer && offset == o.offset && range == o.range && texel == o.texel;
  }
};

class VenusPipeline final : public IPipeline {
 public:
  VenusPipeline(VenusDevice& device, const GraphicsPipelineDesc& desc) : device_(device), desc_(desc), variants_(device.allocator()) {}
  VenusPipeline(VenusDevice& device, const VenusShaderModule* compute) : device_(device), compute_(compute), variants_(device.allocator()) {}
  ~VenusPipeline();
  bool compute() const { return compute_ != nullptr; }
  // The recording that noted the pipeline last (VenusCommands::note_pipeline: each draw notes its pipeline, and a recording keeps each once). Recordings on
  // several threads draw with one pipeline: a stamp that is another's only makes the recording look through its own list.
  uint64_t noted_by() const { return __atomic_load_n(&noted_by_, __ATOMIC_RELAXED); }
  void set_noted_by(uint64_t stamp) { __atomic_store_n(&noted_by_, stamp, __ATOMIC_RELAXED); }
  const GraphicsPipelineDesc& desc() const { return desc_; }
  const VenusShaderModule* compute_module() const { return compute_; }
  // The vertex buffer slot binding b of the pipeline's vertex input reads, and how many bindings there are.
  uint32_t binding_slot(uint32_t b) const { return binding_slot_[b]; }
  uint32_t binding_count() const { return binding_count_; }
  // The stages' modules, in the order of the pipeline's stage slots (CompileOptions::stage_slot).
  uint32_t stage_modules(const VenusShaderModule** out) const;
  // The rows of a draw's constants any of its stages declares (~0u: all): the rows a constant block of a draw with it needs written (VenusCommands::constants_offset).
  uint32_t constant_bytes() const override {
    const uint32_t rows = constant_rows();
    return rows > kMaxShaderConstantBytes / 16 ? ~0u : rows * 16;
  }
  uint32_t constant_rows() const {
    const VenusShaderModule* modules[tgsi::kMaxStages] = {};
    const uint32_t n = stage_modules(modules);
    uint32_t rows = 0;
    for (uint32_t i = 0; i < n && i < tgsi::kMaxStages; ++i)
      if (modules[i] && modules[i]->constant_rows() > rows) rows = modules[i]->constant_rows();
    return rows;
  }

  // A variant's descriptor sets, each field in a list of its own (the walks - who uses a set, which hash it has - read one field of many sets). A set is
  // found by the hash of what it holds (`heads`, then `next`: a chain for each of kBuckets), and holds it as long as the device's set epoch is the one it
  // was written in - VenusDevice::set_epoch, which moves on when an image's views are destroyed and their handles may name other views.
  struct SetCache {
    static constexpr uint32_t kBuckets = 256;   // (a power of two)
    static constexpr uint32_t kNone = ~0u;
    // (so many sets are made before one that is free is written again and what it held forgotten: more than a scene's materials by some way)
    static constexpr uint32_t kKept = 1024;
    explicit SetCache(allocators::IAllocator& a) : sets(a), pools(a), users(a), hashes(a), epochs(a), next(a), contents(a) {
      for (uint32_t& h : heads) h = kNone;
    }
    uint32_t stride = 0;                  // (the writes of a set: the same for every set of a variant)
    uint32_t cursor = 0;                  // (where the next free set is looked for once kKept are made)
    uint32_t heads[kBuckets];
    List<VkDescriptorSet> sets;
    List<VkDescriptorPool> pools;
    List<uint32_t> users;                 // (a bit for each slot whose recording uses the set; 0: free to be written again)
    List<uint64_t> hashes;
    List<uint64_t> epochs;                // (the set epoch it was written in; 0: not in a chain)
    List<uint32_t> next;
    List<VenusSetWrite> contents;         // (`stride` for each set)
  };
  // A variant made for one binding shape.
  struct Variant {
    VenusVariantKey key;
    VkPipeline pipeline = nullptr;
    VkPipelineLayout layout = nullptr;
    VkDescriptorSetLayout set_layout = nullptr;
    // the resources the shaders use (bit masks over tgsi's numbering; storage per stage)
    uint32_t unit_mask = 0, sampler_mask = 0;
    uint32_t texel_mask[tgsi::kMaxStages] = {};
    uint16_t constant_buffer_mask[tgsi::kMaxStages] = {};
    uint64_t storage_mask[tgsi::kMaxStages] = {}, image_mask[tgsi::kMaxStages] = {}, image_buffer_mask[tgsi::kMaxStages] = {};
    const VenusShaderModule* stage_module[tgsi::kMaxStages] = {};   // (whose TgsiBindings number the stage's storage)
    uint32_t stage_count = 0;
    bool constants = false;
    UniquePointer<SetCache> sets;     // (the variant's descriptor sets: set_for; under the device's pipeline lock)
  };
  // The variant for `key`, made on first use. nullptr when the shaders do not compile for it or the host refuses the pipeline. (Takes the device's pipeline
  // lock: what it gives stays where it is, and nothing of it but its sets changes once it is made.)
  Variant* variant(const VenusVariantKey& key);
  // A descriptor set of the variant's layout that holds `content` (what `writes` write, one for one), marked as used by the slot's recording. The variant
  // keeps the sets it has written by what is in them: a draw whose bindings some set already holds - the same material as an earlier draw, or as a frame
  // before - gets that set and nothing is written (`reused`); otherwise a set no recording and no submit still running uses is written here. `keep` false:
  // the content is not looked up later (it names what lives no longer than the recording). nullptr when the pool is out of sets. (Takes the device's
  // pipeline lock, and writes the set under it: a recording on another thread that finds the set finds it written.)
  VkDescriptorSet set_for(Variant& v, uint32_t slot, ArrayView<VkWriteDescriptorSet> writes, ArrayView<const VenusSetWrite> content, bool keep, bool* reused);
  // The sets the recording of slot `slot` used are free again (its submit is through, or it was given up). (Takes the device's pipeline lock.)
  void reset_sets(uint32_t slot);

 private:
  uint64_t noted_by_ = 0;
  bool make(Variant& v);
  bool make_graphics(Variant& v, const VkPipelineShaderStageCreateInfo* stages, uint32_t stage_count);
  VenusDevice& device_;
  GraphicsPipelineDesc desc_{};
  const VenusShaderModule* compute_ = nullptr;
  uint8_t binding_slot_[kMaxVertexBuffers] = {};
  uint32_t binding_count_ = 0;
  Hive<Variant> variants_;   // (pointers to variants stay valid while others are made)
};

// What a recording has for itself until the GPU is through with it (VenusDevice.hpp, "Slots"). Its state and numbers are the device's, under the queue's
// lock; the rest is the recording's while it has the slot and the device's while the slot is pending.
struct VenusSlot {
  explicit VenusSlot(allocators::IAllocator& allocator) : rings(allocator), retired_views(allocator), retired_sets(allocator) {}
  enum class State : uint8_t { Free, Recording, Pending };
  uint32_t index = 0;                          // (its place among the device's slots: what a pipeline's descriptor sets are marked with)
  State state = State::Free;
  bool ahead_used = false;                     // (`ahead` was recorded into for the last submit: reset with `cb`)
  VkCommandBuffer cb = nullptr;                // the recording's commands
  VkCommandBuffer ahead = nullptr;             // what a submit runs before them: staged writes copied in, query pools reset
  VkFence fence = nullptr;
  List<VenusMemory> rings;                     // the chunks of constant blocks (VenusDevice::ring_chunk)
  VkQueryPool pools[VenusDevice::kPoolKinds] = {};
  uint64_t serial = 0;                         // (pending: its submit's number)
  uint64_t client = 0;                         // (whose work it is: the GPU scheduler's client of the thread that submitted it)
  List<VkBufferView> retired_views;            // (the buffer views its recording made)
  List<VenusPipeline*> retired_sets;           // (the pipelines whose descriptor sets it uses)
  VenusQueryReadback* readback = nullptr;      // (its queries, when the submit is left running)
  VenusMemory query_results;                   // (where the submit copies their results: VenusDevice::query_results)
  VenusMemory so_counters;                     // (VenusDevice::stream_output_counters)
};

}  // namespace graphics
