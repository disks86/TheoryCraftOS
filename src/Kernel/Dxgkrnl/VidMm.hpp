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

// Video memory management (WDDM's VidMm): what an allocation is, where its contents live, and when it is on the GPU.
//
// Every allocation has a backing in system memory (the "paging file" of this design) that is always valid unless the GPU holds newer contents; the device object
// (graphics::IImage / IBuffer - the allocation's place in video memory) exists only while the allocation is resident. The manager keeps the resident bytes within the
// adapter's budget by evicting the least recently used allocations that are not in use (writing a colour image back first), and brings an allocation in again, uploading
// the backing, when a command stream needs it. A CPU lock takes the contents back to the system-memory backing; the CPU writes there and the upload happens at the next use.
//
// Depth/stencil images have no backing: their contents are lost when they are evicted (D3D allows it for a depth buffer).
// All calls are made with the Kernel's lock held.
#pragma once
#include "Kernel/Dxgkrnl/DxgTypes.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"

namespace dxgk {

class VidMm;

// The CPU memory of an allocation of a page or more (and of a heap): page-aligned, a whole number of pages, zero-filled, with a count of its users - the
// allocation, and every process view of it (win32k shows it to the process on a lock instead of copying it) - so that a view the CPUs may still see keeps it
// after the allocation has gone. The last user frees it; that may happen in any thread.
class CpuBacking {
 public:
  static constexpr uint64_t kPage = 4096;
  // At least `bytes` bytes (rounded up to pages), with one use for the caller; nullptr without memory.
  static CpuBacking* make(allocators::IAllocator& allocator, uint64_t bytes);
  void retain() { __atomic_add_fetch(&references_, 1, __ATOMIC_ACQ_REL); }
  void release();
  uint8_t* storage() const { return storage_; }
  uint64_t capacity() const { return capacity_; }
  ByteView bytes() const { return ByteView(storage_, capacity_); }

 private:
  CpuBacking(allocators::IAllocator& allocator, uint8_t* storage, uint64_t capacity) : allocator_(allocator), storage_(storage), capacity_(capacity) {}
  ~CpuBacking() = default;
  allocators::IAllocator& allocator_;
  uint8_t* storage_;
  uint64_t capacity_;
  uint32_t references_ = 1;
};

// The tiles of a reserved texture (kAllocReserved), numbered as Direct3D numbers them (what GetResourceTiling reports): each slice of an array or cube - a volume has one - has
// the tiles of its standard levels, level after level, each level's tiles in x, then y, then z order, and then the tiles of its packed levels; the slices follow one another.
// A tile holds tile_shape(element_bytes, volume) elements - texels, or 4 x 4 blocks of a block-compressed format - in the heap as rows of `shape.width` elements, the rows of one
// slice of the tile before those of the next (the part of an edge tile outside the level is not used). A level is standard when it is at least a tile in every direction (in
// texels, Direct3D's tier 2 rule); it and the finer ones are, the coarser ones are packed: per slice, their elements level after level - a volume's level slice after slice -, row
// by row, over as many tiles as they fill (an element never straddles two tiles: element_bytes divides kTileBytes).
constexpr uint32_t kMaxReservedLevels = 16;
struct ReservedLayout {
  uint32_t element_bytes = 0;    // an element in the heaps (narrower than the image's pixel for AllocationDesc::tile_narrow)
  uint32_t image_bytes = 0;      // ... and in the backing
  uint32_t block = 1;            // texels per element across and down: 4 for a block-compressed format
  bool volume = false;
  // The standard swizzle (kTileStandardSwizzle): where an element (x, y, z) of a standard level's tile is in it - the bits of x * element_bytes, y and z deposited into these masks of
  // the 16 bits of the offset (Direct3D's patterns, as src/Windows/tcos_swizzle.h has them); 0: rows. The packed levels stay rows of elements (their layout is the adapter's).
  uint32_t swizzle_x = 0, swizzle_y = 0, swizzle_z = 0;
  TileShape shape;               // in elements
  uint32_t mips = 0, slices = 1, standard = 0;
  uint64_t first[kMaxReservedLevels] = {}, columns[kMaxReservedLevels] = {}, rows[kMaxReservedLevels] = {}, deep[kMaxReservedLevels] = {};   // a standard level's tiles in one slice
  uint64_t packed_first = 0;     // the packed levels' first tile in a slice
  uint64_t packed_bytes = 0, packed_tiles = 0;   // ... their elements' bytes in one slice, and the tiles they fill
  uint64_t per_slice = 0, total = 0;
};
// False for a description that has no tiles (not a texture of a format with a tile shape).
bool reserved_layout(const AllocationDesc& d, ReservedLayout* out);
// A level's elements across and down, and its depth (a volume's slices there; 1 for the other kinds).
uint32_t reserved_elements_x(const ReservedLayout& l, const AllocationDesc& d, uint32_t level);
uint32_t reserved_elements_y(const ReservedLayout& l, const AllocationDesc& d, uint32_t level);
uint32_t reserved_depth(const AllocationDesc& d, uint32_t level);

// VidMm::set_mirror's modes.
constexpr uint32_t kMirrorInteger = 1u << 0, kMirrorWriteBack = 1u << 1;

class Allocation {
 public:
  Allocation(VidMm& manager, allocators::IAllocator& allocator, const AllocationDesc& desc, uint64_t id);
  ~Allocation();
  Allocation(const Allocation&) = delete;
  Allocation& operator=(const Allocation&) = delete;

  uint64_t id() const { return id_; }
  VidMm& manager() const { return manager_; }
  // What being resident costs against the adapter's budget.
  uint64_t device_bytes() const { return device_bytes_; }
  const AllocationDesc& desc() const { return desc_; }
  bool is_buffer() const { return (desc_.flags & (kAllocVertexBuffer | kAllocIndexBuffer | kAllocQueryResult | kAllocUnorderedAccess | kAllocStreamOutput | kAllocConstantBuffer | kAllocHeap)) != 0; }
  bool reserved() const { return reserved_; }   // a reserved (tiled) buffer or texture: see kAllocReserved
  uint64_t tile_count() const { return tiles_.count(); }
  bool is_heap() const { return (desc_.flags & kAllocHeap) != 0; }
  bool placed() const { return static_cast<bool>(heap_); }   // its backing is a part of a heap's memory
  const SharedPointer<Allocation>& heap() const { return heap_; }
  uint64_t heap_offset() const { return heap_offset_; }
  bool is_constant_buffer() const { return (desc_.flags & kAllocConstantBuffer) != 0; }
  // Direct3D 12 resource states (kAllocTrackState): the state the last stream that ran the allocation's barriers left it in.
  bool state_tracked() const { return state_tracked_; }
  bool centre_samples() const { return centre_samples_; }   // made with kAllocCentreSamples
  uint32_t state() const { return state_; }
  void set_state(uint32_t state) { state_ = state; }
  bool is_query_result() const { return (desc_.flags & kAllocQueryResult) != 0; }
  bool is_image() const { return !is_buffer(); }
  bool is_depth() const { return dxgk::is_depth(desc_.format); }
  bool is_staging() const { return (desc_.flags & kAllocStaging) != 0; }
  // (a constant buffer only on a device that binds them - kFeature3BoundConstantBuffers -, which gave it device bytes: VidMm::create)
  bool can_be_resident() const { return !is_staging() && !is_query_result() && (!is_constant_buffer() || device_bytes_ != 0) && !is_heap(); }
  bool resident() const { return image_ != nullptr || buffer_ != nullptr; }
  bool gpu_newer() const { return gpu_newer_; }   // the device holds contents the backing lacks (or will: a GPU write recorded and not yet run)
  // Query results that a stream's last command buffer has yet to write into it, or copy into it (Adapter::complete_pending_results).
  bool results_pending() const { return pending_results_ != 0; }
  // Where a stream's walk found the allocation in its list last (StreamRunner::slot_of): a guess the walk checks against its list, so that whatever another
  // walk left here does no harm.
  uint32_t slot_hint() const { return __atomic_load_n(&slot_hint_, __ATOMIC_RELAXED); }
  void set_slot_hint(uint32_t slot) const { __atomic_store_n(&slot_hint_, slot, __ATOMIC_RELAXED); }
  void add_pending_results() { ++pending_results_; }
  // Writes of it queued behind the work that uses it (Adapter::queue_write), and the context whose queue they are in: a stream of another context that
  // uses it has them run first (Kernel::render).
  // How many queued submissions hold it, and whose queue they are in (Adapter::queue counts, a submission's end takes away): what Adapter::allocation_in_use
  // and sole_user answer without looking through the queues. Once two contexts' queues have held it at a time it counts as used by several until none does.
  uint32_t queued_uses() const { return queued_uses_; }
  const void* sole_queue() const { return queued_uses_ && !queue_mixed_ ? queue_owner_ : nullptr; }
  void use_queued(const void* queue) {
    if (queued_uses_++ == 0) queue_owner_ = queue, queue_mixed_ = false;
    else if (queue_owner_ != queue) queue_mixed_ = true;
  }
  void use_done() {
    if (queued_uses_ && --queued_uses_ == 0) queue_owner_ = nullptr, queue_mixed_ = false;
  }
  uint32_t queued_writes() const { return queued_writes_; }
  const void* write_queue() const { return write_queue_; }
  void write_queued(const void* queue) { ++queued_writes_, write_queue_ = queue; }
  void write_done() {
    if (queued_writes_ && --queued_writes_ == 0) write_queue_ = nullptr;
  }
  void remove_pending_results() { if (pending_results_) --pending_results_; }
  uint32_t mip_levels() const { return desc_.mip_levels; }
  // The 2D images of level 0 of the allocation (1 for a plain texture, 6 a cube); they follow each other in the backing, each width * height pixels.
  uint32_t layers() const { return graphics::image_layer_count(desc_.kind, desc_.layers); }
  // ... and of level `level` (a volume's levels are half as deep each).
  uint32_t level_layers(uint32_t level) const { return graphics::level_layer_count(desc_.kind, desc_.layers, level); }
  graphics::TextureKind texture_kind() const { return desc_.kind; }
  uint32_t pitch() const { return is_image() ? desc_.width * pixel_bytes(desc_.format) : 0; }

  // The system-memory backing (empty for depth images). Little-endian words in desc().format's layout; the levels of a mipmapped texture follow each other.
  ConstByteView backing() const { return cpu_; }
  ByteView writable_backing() { return cpu_; }
  // The block the backing lies in, and where the backing starts in it (placed: the heap's block); nullptr when it has none (a backing under a page).
  CpuBacking* cpu_block() const { return heap_ ? heap_->cpu_block_ : cpu_block_; }
  uint64_t cpu_block_offset() const { return heap_ ? heap_offset_ : 0; }
  // Where level `level` starts in the backing and how many bytes it has (all its layers, one after the other); false for a level the allocation does not have.
  // The backing holds the levels one after the other, each level its layers (a volume's level: its slices there) one after the other.
  bool level_range(uint32_t level, uint64_t* offset, uint64_t* bytes) const;
  // The same for one layer of a level (a subresource), and the bytes one layer of a level has (image_level_bytes of its size).
  bool subresource_range(uint32_t level, uint32_t layer, uint64_t* offset, uint64_t* bytes) const;
  uint64_t subresource_bytes(uint32_t level) const;

  // A stream output buffer: how far the last stream output into it got (an offset in the buffer).
  uint64_t stream_output_filled() const { return buffer_ ? buffer_->stream_output_filled() : so_filled_; }

  graphics::IImage* image() const { return image_; }
  graphics::IBuffer* buffer() const { return buffer_; }
  uint32_t lock_count() const { return lock_count_; }

  // How often the contents changed (a CPU write, a GPU write, an aliasing switch): what a mirror compares with what it copied.
  uint64_t version() const { return version_; }
  // A mirror (VidMm::set_mirror): an image whose contents are other images' - each source a layer of it - kept up to date by the command streams that use it.
  bool is_mirror() const { return mirror_sources_.count() != 0; }
  bool writes_back() const { return (mirror_mode_ & kMirrorWriteBack) != 0; }
  // Whether a mirror has ever shown it (it stays so): its contents are then also another image's, brought up to date when that one is used.
  bool mirrored() const { return mirrored_; }
  // The manager's clock when the device object was last asked for (VidMm::make_resident, touch): VidMm::clock() taken before is less.
  uint64_t last_use() const { return last_use_; }

 private:
  friend class VidMm;
  VidMm& manager_;
  allocators::IAllocator& allocator_;
  AllocationDesc desc_;
  uint64_t id_;
  ByteView cpu_;
  CpuBacking* cpu_block_ = nullptr;    // (owned: one use; cpu_ is its first bytes)
  graphics::IImage* image_ = nullptr;
  graphics::IBuffer* buffer_ = nullptr;
  SharedPointer<Allocation> heap_;     // placed: the heap (kept alive by it)
  uint64_t heap_offset_ = 0;
  List<Allocation*> placed_;           // a heap: the allocations placed in it
  List<Allocation*> tile_users_;       // ... and the reserved ones with tiles in it
  struct TileBinding {
    SharedPointer<Allocation> heap;
    uint64_t offset = 0;
    bool changed = false;              // (scatter_tiles: the tile's bytes differ from what its heap holds)
  };
  List<TileBinding> tiles_;            // a reserved buffer or texture: where each of its tiles is (a null heap: nowhere), in ReservedLayout's order for a texture
  bool reserved_ = false;
  bool centre_samples_ = false;   // kAllocCentreSamples: a multisampled image with every sample at the pixel's centre
  bool state_tracked_ = false;
  mutable uint32_t slot_hint_ = 0;
  uint32_t state_ = 0;
  uint64_t so_filled_ = 0;   // a stream output buffer: how far the last stream output into it got (kept while the device object is gone)
  uint64_t device_bytes_ = 0;    // what residency costs
  bool device_stale_ = true;     // the device object (if any) lacks the backing's current contents
  // ... of a buffer, only these bytes (stale_all: everything; note_cpu_write_range narrows it when the device had the rest)
  uint64_t stale_lo_ = 0, stale_hi_ = ~uint64_t{0};
  void stale_all() { device_stale_ = true, stale_lo_ = 0, stale_hi_ = ~uint64_t{0}; }
  void stale_none() { device_stale_ = false, stale_lo_ = 0, stale_hi_ = ~uint64_t{0}; }
  bool cpu_written_ = false;     // something other than the GPU wrote the backing since creation (a device that cannot take pixels may skip the upload of an allocation nobody wrote)
  uint32_t pending_results_ = 0;   // (the Adapter's pending query records that write it)
  uint32_t queued_writes_ = 0;
  const void* write_queue_ = nullptr;
  uint32_t queued_uses_ = 0;
  const void* queue_owner_ = nullptr;
  bool queue_mixed_ = false;
  bool gpu_newer_ = false;       // the device object holds contents the backing lacks
  uint32_t lock_count_ = 0;
  uint32_t pin_count_ = 0;
  mutable uint64_t last_use_ = 0;   // (mutable: VidMm::touch notes a use of an allocation the stream holds as const)
  uint64_t version_ = 0;
  bool mirrored_ = false;
  struct MirrorSource {
    SharedPointer<Allocation> source;
    uint32_t level = 0, layer = 0;  // the subresource of the source the mirror's layer shows (level 0 of a 2D image)
    uint64_t seen = ~uint64_t{0};   // the source's version the mirror's layer was copied from (none yet)
  };
  List<MirrorSource> mirror_sources_;   // a mirror: its layers' sources, in order
  uint32_t mirror_mode_ = 0;            // kMirror* flags
  uint32_t mirror_channels_ = 0;        // a mirror that writes back: the channels it gives its source (bit 0 red .. bit 3 alpha)
};

// The device's format of a wide allocation format (is_wide), Undefined for another. A storage image's view of a wide allocation may name another wide format of the same pixel size (the
// views of a typeless resource): `view` 0 (Unknown) is the allocation's own; false for a view it cannot have.
graphics::Format device_wide_format(Format f);
bool storage_view_format(Format allocation, Format view, graphics::Format* out);

class VidMm {
 public:
  // `local_budget`: bytes that may be resident at once; `system_limit`: bytes of backing that may exist.
  VidMm(allocators::IAllocator& allocator, graphics::IGraphicsDevice& device, uint64_t local_budget, uint64_t system_limit);
  ~VidMm();
  VidMm(const VidMm&) = delete;
  VidMm& operator=(const VidMm&) = delete;

  graphics::IGraphicsDevice& device() { return device_; }
  // What allocations of a format numbered from 64 may be (graphics::FormatCap bits), and the largest width and height of a texture of this device.
  uint32_t format_caps(Format f) const;
  uint32_t max_image_dimension() const;
  allocators::IAllocator& allocator() { return allocator_; }
  uint64_t budget() const { return budget_; }
  uint64_t resident_bytes() const { return resident_bytes_; }
  uint64_t system_bytes() const { return system_bytes_; }
  uint32_t resident_count() const { return static_cast<uint32_t>(resident_.count()); }

  // Checks a description and makes the allocation (zero-filled, not resident). kInvalidParameter for a bad description, kGraphicsNoVideoMemory when the system-memory
  // limit is reached, kNoMemory when memory ran out.
  // `heap`: for a placed allocation (desc.heap), the heap allocation, already looked up by the caller.
  NtStatus create(const AllocationDesc& desc, SharedPointer<Allocation>* out, const SharedPointer<Allocation>& heap = SharedPointer<Allocation>());

  // Puts the allocation on the GPU with its current contents, evicting others if the budget needs it: kGraphicsNoVideoMemory when it cannot be made to fit.
  NtStatus make_resident(Allocation& a);
  // Takes it off the GPU (the contents are written back first); a pinned allocation is not evicted.
  bool evict(Allocation& a);
  // Evicts everything that can be.
  void trim();
  // Makes the backing hold the current contents (reads the device object back if the GPU wrote it). False if the read-back failed.
  bool read_back(Allocation& a);
  // The CPU changed the backing: the device object is stale. / The GPU changed the device object: the backing is stale.
  // Placed allocations that overlap share memory but have device objects of their own. The CPU or the GPU writing one makes the device objects of the ones that overlap it stale, and
  // `switch_alias` (the aliasing barrier) says the use passes from `outgoing` to `incoming`: what the GPU holds for the first is written to the memory, the second is uploaded from it.
  // The GPU must have run what was recorded before it.
  bool switch_alias(Allocation& outgoing, Allocation& incoming);
  // Reserved buffers: `count` tiles from `first` are put at `heap_offset` (a multiple of kTileBytes) of `heap` on, or nowhere (a null heap). The buffer's contents are gathered from the tiles whenever
  // the device or the CPU takes them and scattered back when the GPU's or the CPU's writes arrive.
  NtStatus map_tiles(Allocation& reserved, uint32_t first, const SharedPointer<Allocation>& heap, uint64_t heap_offset, uint32_t count);
  // Direct3D's CopyTiles: `count` tiles of a reserved allocation from `first` on, the 64 KiB each holds in its heap, to (`to_buffer`) or from `buffer` (a plain buffer) at `offset`
  // on, one after the other. A tile mapped nowhere gives zeros and drops what it is given. What the GPU wrote into the tiles' heaps comes back first; every allocation sharing a
  // heap that was written is stale afterwards. False when a read-back failed or the ranges are not inside the allocations.
  bool copy_tiles(Allocation& reserved, uint32_t first, uint32_t count, Allocation& buffer, uint64_t offset, bool to_buffer);
  void note_cpu_write(Allocation& a);
  // The same for bytes [offset, offset + size) of it alone (a buffer of its own: the next upload sends only what was written since the last; otherwise as note_cpu_write).
  void note_cpu_write_range(Allocation& a, uint64_t offset, uint64_t size);
  // Bytes [offset, offset + size) of the backing made current (read_back for that part of a buffer of its own; otherwise read_back). False if the device would not give them.
  bool read_back_range(Allocation& a, uint64_t offset, uint64_t size);
  void note_gpu_write(Allocation& a);

  // Mirrors: `mirror` (a texture of one sample, 2D or a 2D array, not placed or reserved) shows `sources` - 2D images of one level and sample of its size whose pixels have the
  // same channels of the same width as its own (the four-channel 8- and 16-bit formats, normalised or integer, or the one- and two-channel 8- and 16-bit formats of any kind, each
  // its own family): source n is layer n of an array, a 2D mirror has one source; a mirror of several levels (with `subresources`) has a source for each of its subresources, levels
  // first - source n is layer n % layers of level n / layers. Its contents are the sources'
  // bytes; kMirrorInteger makes the alpha of a four-channel mirror the integer 1 (the mirror is an integer image showing a normalised one: Direct3D's R8_UINT view of an NV12 plane), kMirrorWriteBack
  // gives the `channels` the GPU drew into the mirror back to its one source once the pass that drew is over (a render target of that integer view). The kernel's devices
  // have no views of other formats or of several images, so a mirror is a copy: command streams bring it up to date (refresh_mirror) before it is sampled or drawn into.
  // An empty `sources` makes it an ordinary image again. kInvalidParameter for images that cannot be mirrored so.
  // `subresources` (with graphics::kFeature2MipmappedLayers; empty: level 0 of each 2D source) names the subresource of each source the layer shows: its level in the low 16 bits,
  // its layer (a volume's slice at that level) in the high 16 - a level and layer of an array, a cube or a volume, or a level of a 2D texture, of the mirror's size.
  NtStatus set_mirror(Allocation& mirror, ArrayView<const SharedPointer<Allocation>> sources, uint32_t mode, uint32_t channels, ArrayView<const uint32_t> subresources = ArrayView<const uint32_t>());
  // Whether bringing the mirror up to date needs a source's contents back from the GPU (the GPU must have run what was recorded first: refresh_mirror then reads them).
  bool mirror_needs_read_back(const Allocation& mirror) const;
  // Copies the sources that changed since their last copy into the mirror. A source whose newest contents are still on the GPU is read back when `may_read_back`, else left as
  // the mirror last saw it (`stale` set). False if a read-back or a copy failed.
  bool refresh_mirror(Allocation& mirror, bool may_read_back, bool* stale = nullptr);
  // A mirror that writes back, drawn into: its channels go into its source (whose other channels stay). The GPU must have run the drawing. False if the read-back failed.
  bool write_back_mirror(Allocation& mirror);
  // The backing has been thrown away by the caller (a discard lock): the GPU's contents are no longer wanted.
  void discard_gpu_contents(Allocation& a) { a.gpu_newer_ = false; }

  // A pinned allocation is not evicted: the working set of a command stream being run.
  // The clock of uses: an allocation whose last_use() is above a value read here had its device object asked for since.
  uint64_t clock() const { return clock_; }
  void touch(const Allocation& a) { a.last_use_ = ++clock_; }
  void pin(Allocation& a) { ++a.pin_count_; }
  void unpin(Allocation& a) { if (a.pin_count_) --a.pin_count_; }
  void lock_taken(Allocation& a) { ++a.lock_count_; }
  void lock_released(Allocation& a) { if (a.lock_count_) --a.lock_count_; }

  // The uploads and read-backs go through the logical 0xAARRGGBB the devices use; these convert a whole level between that and the backing's layout.
  static uint32_t to_logical(Format f, uint32_t word);
  static uint32_t from_logical(Format f, uint32_t pixel);

 private:
  friend class Allocation;
  void forget(Allocation& a);   // called by ~Allocation
  bool upload(Allocation& a);
  bool upload_contents(Allocation& a);     // (upload without a reserved allocation's tiles and residency)
  void push_residency(Allocation& a);
  bool move_depth_planes(Allocation& a, bool to_device);
  void settle_tiles(Allocation& a);
  void flush_heap_writers(Allocation& heap, const Allocation* except);
  void heap_changed(Allocation& heap, const Allocation* except);
  void forget_tile_user(Allocation& heap, Allocation& reserved);
  bool upload_compressed(Allocation& a);   // (the part of upload for a block-compressed texture)
  bool upload_packed32(Allocation& a);
  bool read_back_packed32(Allocation& a);
  bool native_compressed(Format f) const;   // (a block-compressed format the device samples as blocks)
  void gather_tiles(Allocation& a);
  void scatter_tiles(Allocation& a);
  void release_device_object(Allocation& a);
  bool evict_for(uint64_t needed, const Allocation* keep);
  bool create_device_object(Allocation& a);

  allocators::IAllocator& allocator_;
  graphics::IGraphicsDevice& device_;
  uint64_t budget_, system_limit_;
  uint64_t resident_bytes_ = 0, system_bytes_ = 0;
  uint64_t clock_ = 0, next_id_ = 1;
  List<Allocation*> resident_;
  ByteBuffer scratch_;   // the converted pixels of an upload or read-back
};

}  // namespace dxgk
