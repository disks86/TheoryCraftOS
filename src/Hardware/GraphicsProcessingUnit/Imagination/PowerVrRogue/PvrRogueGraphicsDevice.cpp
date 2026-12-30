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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueGraphicsDevice.hpp"

#if defined(PVR_ROGUE_GRAPHICS_DEVICE)

#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueControlStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCsbPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRoguePppState.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRenderState.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRenderTarget.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStreamWriter.hpp"
#include "Utility/StringView.hpp"

namespace hardware::pvr_rogue {

namespace g = graphics;
namespace ta = csb::ta;

namespace {

constexpr uint64_t kChunk = PvrRogueBuffer::kChunkBytes;
constexpr uint64_t kSegmentBytes = 2048;          // a VDM control-stream segment
constexpr uint32_t kScissorEntries = 256;         // distinct scissors of one pass
constexpr uint32_t kEotSharedRegisters = 2 * 8;   // the pixel_event program writes 8 64-bit words
constexpr uint32_t kPollWaitUs = 1000;
constexpr uint32_t kFloatZero = 0, kFloatOne = f32::kOne;
constexpr uint64_t kPdsBase = kHeaps[static_cast<uint32_t>(HeapId::PdsCodeData)].base;

uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
uint32_t bits_of(float value) { return __builtin_bit_cast(uint32_t, value); }

template <typename T, typename Base>
T* owned(const Hive<T>& hive, const Base* object) {
  if (object == nullptr) return nullptr;
  ObjectCursor cursor;
  for (bool more = hive.first(&cursor); more; more = hive.next(&cursor)) {
    T* element = hive.element(cursor);
    if (static_cast<const Base*>(element) == object) return element;
  }
  return nullptr;
}

void store32(ByteView bytes, uint64_t at, uint32_t value) {
  for (uint32_t k = 0; k < 4; ++k) bytes[at + k] = static_cast<uint8_t>(value >> (8 * k));
}
uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}

// The words of a control-stream segment. Safe: a segment is 4-byte aligned memory inside one DMA piece (page aligned), owned by the arena, which
// lives until shutdown().
ArrayView<uint32_t> words_of(ByteView bytes) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / sizeof(uint32_t));
}

// Copies into / out of a buffer object piece by piece (pieces are kChunk bytes from offset 0), cleaning or invalidating the device's view.
[[nodiscard]] bool bo_write(const PvrRogueBuffer& bo, uint64_t offset, ConstByteView bytes) {
  if (offset > bo.size() || bytes.size() > bo.size() - offset) [[unlikely]] return false;
  for (uint64_t done = 0; done < bytes.size();) {
    const uint64_t at = offset + done, room = kChunk - at % kChunk, left = bytes.size() - done;
    const uint64_t n = room < left ? room : left;
    ByteView piece = bo.piece(at, n);
    if (piece.size() != n || !piece.copy_from(bytes.subview(done, n))) [[unlikely]] return false;
    driver::dma_clean(piece);
    done += n;
  }
  return true;
}
[[nodiscard]] bool bo_read(const PvrRogueBuffer& bo, uint64_t offset, ByteView out) {
  if (offset > bo.size() || out.size() > bo.size() - offset) [[unlikely]] return false;
  for (uint64_t done = 0; done < out.size();) {
    const uint64_t at = offset + done, room = kChunk - at % kChunk, left = out.size() - done;
    const uint64_t n = room < left ? room : left;
    ByteView piece = bo.piece(at, n);
    if (piece.size() != n) [[unlikely]] return false;
    driver::dma_invalidate(piece);
    if (!out.subview(done, n).copy_from(ConstByteView(piece))) [[unlikely]] return false;
    done += n;
  }
  return true;
}

// The words of a PDS program as bytes at `at` of `view`.
void put_words(ByteView view, uint64_t at, ArrayView<const uint32_t> words) {
  for (uint64_t i = 0; i < words.size(); ++i) store32(view, at + i * 4, words[i]);
}

// Mesa's VDM CAM size and instances per task for a vertex of `outputs` UVS dwords with rasterisation (PowerVrRogue.md section 11 gives the field,
// not the values: status file, open gaps "Graphics device").
void vertex_cam_size(const PvrRogueDeviceInfo& info, uint32_t core_cam_size, uint32_t outputs, uint32_t* cam_size, uint32_t* max_instances) {
  const uint32_t uvs = (outputs + 1 + 4) * 4;
  const uint32_t cam = core_cam_size != 0 ? core_cam_size : 32;
  if (info.has(Feature::SimpleInternalParameterFormat) && cam < 96) {
    if (uvs < 14 * 4) {
      *cam_size = cam - 1 < 31 ? cam - 1 : 31;
      *max_instances = 16;
    } else if (uvs < 20 * 4) {
      *cam_size = 15, *max_instances = 16;
    } else if (uvs < 28 * 4) {
      *cam_size = 11, *max_instances = 12;
    } else if (uvs < 44 * 4) {
      *cam_size = 7, *max_instances = 8;
    } else if (info.has(Feature::SimpleInternalParameterFormatV2) || uvs < 64 * 4) {
      *cam_size = 7, *max_instances = 4;
    } else {
      *cam_size = 3, *max_instances = 2;
    }
    return;
  }
  // (UVS_VTX_ENTRIES is not in the device information: Mesa's default of 144, below 288, gives 16 instances)
  if (uvs <= 32 * 4) {
    *cam_size = cam - 1 < 95 ? cam - 1 : 95;
    *max_instances = 0;
  } else if (uvs <= 48 * 4) {
    *cam_size = 63, *max_instances = 16;
  } else if (uvs <= 64 * 4) {
    *cam_size = 31, *max_instances = 16;
  } else {
    *cam_size = 15, *max_instances = 16;
  }
}

constexpr char kClearProgram[] = "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  switch (failure) {
    case GdFailure::None: return "none";
    case GdFailure::NotRecorded: return "not a finished recording of this device";
    case GdFailure::BadPass: return "bad render pass";
    case GdFailure::BadDraw: return "bad draw";
    case GdFailure::StateRefused: return "state refused";
    case GdFailure::TooLarge: return "too large";
    case GdFailure::OutOfMemory: return "out of memory";
    case GdFailure::SubmitRefused: return "submit refused";
    case GdFailure::JobFailed: return "job failed";
    case GdFailure::Busy: return "busy";
    case GdFailure::Unsupported: return "unsupported";
    case GdFailure::NotReady: return "not ready";
  }
  return "?";
}

// --- Objects.

class PvrRogueGdBuffer final : public g::IBuffer {
 public:
  PvrRogueGdBuffer(allocators::IAllocator& allocator, PvrRogueGraphicsDevice& device, uint64_t size) : device_(device), shadow_(allocator), size_(size) {}
  [[nodiscard]] bool init() { return shadow_.put_zeros(size_); }
  uint64_t size() const override { return size_; }
  ByteView map() override {
    (void)device_.wait_idle();   // (the GPU may still read it)
    return shadow_.writable_view();
  }
  void unmap() override { (void)bo_write(*memory.bo, 0, shadow_.view()); }
  void unmap_range(uint64_t offset, uint64_t size, bool others_unused) override {
    (void)others_unused;
    ConstByteView range;
    if (!shadow_.view().try_subview(offset, size, &range)) [[unlikely]] return;
    (void)bo_write(*memory.bo, offset, range);
  }
  bool write(uint64_t offset, ConstByteView bytes, bool whole) override {
    (void)whole;
    ByteView range;
    if (!shadow_.writable_view().try_subview(offset, bytes.size(), &range)) [[unlikely]] return false;
    if (!device_.wait_idle()) [[unlikely]] return false;
    return range.copy_from(bytes) && bo_write(*memory.bo, offset, bytes);
  }
  bool read_back() override {
    if (!device_.wait_idle()) [[unlikely]] return false;
    return bo_read(*memory.bo, 0, shadow_.writable_view());
  }
  PvrRogueGdMemory memory;

 private:
  PvrRogueGraphicsDevice& device_;
  ByteBuffer shadow_;
  uint64_t size_;
};

class PvrRogueGdImage final : public g::IImage {
 public:
  PvrRogueGdImage(PvrRogueGraphicsDevice& device, const g::ImageDesc& desc) : device_(device), desc_(desc) {}
  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  bool colour() const { return desc_.format != g::Format::D32Float; }
  // 0xAARRGGBB from memory: B8G8R8A8 is that word; R8G8B8A8 has red and blue swapped.
  uint32_t to_argb(uint32_t word) const {
    if (desc_.format == g::Format::B8G8R8A8Unorm) return word;
    return (word & 0xFF00FF00u) | (word & 0xFFu) << 16 | (word >> 16 & 0xFFu);
  }
  bool read_pixels(ArrayView<uint32_t> out) override {
    const uint64_t pixels = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (!colour() || out.size() != pixels) [[unlikely]] return false;
    if (!device_.wait_idle()) [[unlikely]] return false;
    for (uint64_t at = 0; at < pixels * 4; at += kChunk) {
      const uint64_t n = pixels * 4 - at < kChunk ? pixels * 4 - at : kChunk;
      ByteView piece = memory.bo->piece(at, n);
      if (piece.size() != n) [[unlikely]] return false;
      driver::dma_invalidate(piece);
      for (uint64_t i = 0; i < n; i += 4) out[(at + i) / 4] = to_argb(load32(piece, i));
    }
    return true;
  }
  bool write_pixels(ArrayView<const uint32_t> pixels) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (!colour() || pixels.size() != count) [[unlikely]] return false;
    if (!device_.wait_idle()) [[unlikely]] return false;
    for (uint64_t at = 0; at < count * 4; at += kChunk) {
      const uint64_t n = count * 4 - at < kChunk ? count * 4 - at : kChunk;
      ByteView piece = memory.bo->piece(at, n);
      if (piece.size() != n) [[unlikely]] return false;
      for (uint64_t i = 0; i < n; i += 4) store32(piece, i, to_argb(pixels[(at + i) / 4]));   // (the swap is its own inverse)
      driver::dma_clean(piece);
    }
    return true;
  }
  PvrRogueGdMemory memory;
  uint32_t zls_stride = 0;   // depth: bytes of the tile-aligned extent

 private:
  PvrRogueGraphicsDevice& device_;
  g::ImageDesc desc_;
};

class PvrRogueGdShaderModule final : public g::IShaderModule {
 public:
  PvrRogueGdShaderModule(allocators::IAllocator& allocator, g::ShaderStage stage) : text(allocator), stage_(stage) {}
  g::ShaderStage stage() const override { return stage_; }
  ByteBuffer text;

 private:
  g::ShaderStage stage_;
};

// A vertex attribute as the vertex PDS program fetches it.
struct GdAttribute {
  uint32_t location = 0, offset = 0, slot = 0, step_rate = 1;
  bool per_instance = false;
};

class PvrRogueGdPipeline final : public g::IPipeline {
 public:
  explicit PvrRogueGdPipeline(allocators::IAllocator& allocator) : vs(allocator), fs(allocator) {}
  gpu::ShaderBinary vs, fs;
  PvrRogueGdMemory code;
  uint64_t vs_offset = 0, fs_offset = 0;   // USC-heap offsets
  GdAttribute attributes[kGdVertexAttributes];
  uint32_t attribute_count = 0;
  uint32_t strides[kGdVertexBuffers] = {};
  uint32_t targets = 1;
  ta::Cullmode cull = ta::Cullmode::kNoCulling;
  bool depth_test = false, depth_write = false, depth_clip = true;
  ta::Passtype passtype = ta::Passtype::kOpaque;
};

struct PvrRogueGraphicsDevice::ClearProgram {
  explicit ClearProgram(allocators::IAllocator& allocator) : binary(allocator) {}
  gpu::ShaderBinary binary;
  PvrRogueGdMemory code;
  uint64_t usc_offset = 0;
  uint32_t targets = 0;
};

// A submit's memory: blocks of at most one piece, never crossing a piece.
struct PvrRogueGraphicsDevice::Arena {
  PvrRogueGdMemory* memory = nullptr;
  uint64_t used = 0;
  [[nodiscard]] bool alloc(uint64_t bytes, uint64_t alignment, ByteView* view, uint64_t* address) {
    if (bytes == 0 || bytes > kChunk) [[unlikely]] return false;
    uint64_t at = align_up(used, alignment);
    if (at / kChunk != (at + bytes - 1) / kChunk) at = align_up(at, kChunk);
    if (at > memory->bytes || bytes > memory->bytes - at) [[unlikely]] return false;
    *view = memory->bo->piece(at, bytes);
    if (view->size() != bytes) [[unlikely]] return false;
    view->fill(0);
    *address = memory->address + at;
    used = at + bytes;
    return true;
  }
  void clean() const {
    for (uint64_t at = 0; at < used; at += kChunk) {
      const uint64_t n = used - at < kChunk ? used - at : kChunk;
      driver::dma_clean(memory->bo->piece(at, n));
    }
  }
};

// Control-stream segments from the general arena.
class PvrRogueGraphicsDevice::Segments final : public ICsSegmentSource {
 public:
  explicit Segments(Arena* arena) : arena_(arena) {}
  bool next_segment(CsSegment* out) override {
    ByteView view;
    uint64_t address = 0;
    if (!arena_->alloc(kSegmentBytes, 128, &view, &address)) [[unlikely]] return false;
    out->words = words_of(view);
    out->gpu_address = address;
    return true;
  }

 private:
  Arena* arena_;
};

// --- The device.

PvrRogueGraphicsDevice::PvrRogueGraphicsDevice(allocators::IAllocator& allocator, PvrRogueDevice& device)
    : allocator_(allocator), device_(device), backend_(allocator), eot_code_(allocator), buffers_(allocator), images_(allocator), modules_(allocator),
      pipelines_(allocator), recorders_(allocator), clear_programs_(allocator) {}

PvrRogueGraphicsDevice::~PvrRogueGraphicsDevice() { shutdown(); }

Optional<uint64_t> PvrRogueGraphicsDevice::va_allocate(HeapId heap, uint64_t bytes) {
  const uint32_t h = static_cast<uint32_t>(heap);
  const uint64_t start = kHeaps[h].base + kGdHeapStart, size = kHeaps[h].size - kGdHeapStart;
  auto take = [&](auto& ranges) -> Optional<uint64_t> {
    if (!va_ready_[h]) {
      if (!ranges.reset(start, size)) [[unlikely]] return {};
      va_ready_[h] = true;
    }
    return ranges.allocate(bytes, kGpuPage);
  };
  switch (heap) {
    case HeapId::General: return take(va_general_);
    case HeapId::PdsCodeData: return take(va_pds_);
    case HeapId::UscCode: return take(va_usc_);
    case HeapId::Rgnhdr: return take(va_rgnhdr_);
    default: return {};   // (the device maps into no other heap)
  }
}

void PvrRogueGraphicsDevice::va_release(HeapId heap, uint64_t address) {
  switch (heap) {
    case HeapId::General: (void)va_general_.release(address); break;
    case HeapId::PdsCodeData: (void)va_pds_.release(address); break;
    case HeapId::UscCode: (void)va_usc_.release(address); break;
    case HeapId::Rgnhdr: (void)va_rgnhdr_.release(address); break;
    default: break;
  }
}

void PvrRogueGraphicsDevice::va_reset() {
  for (bool& ready : va_ready_) ready = false;
}

bool PvrRogueGraphicsDevice::map_memory(HeapId heap, uint64_t bytes, uint64_t flags, PvrRogueGdMemory* out) {
  if (bytes > kHeaps[static_cast<uint32_t>(heap)].size) [[unlikely]] return fail(GdFailure::OutOfMemory);
  const uint64_t rounded = align_up(bytes == 0 ? 1 : bytes, kGpuPage);
  const Optional<uint64_t> address = va_allocate(heap, rounded);
  if (!address.has_value()) [[unlikely]] return fail(GdFailure::OutOfMemory);
  if (!map_memory_at(address.value(), rounded, flags, out)) [[unlikely]] {
    va_release(heap, address.value());
    return false;
  }
  out->heap = static_cast<int8_t>(heap);
  return true;
}

bool PvrRogueGraphicsDevice::map_memory_at(uint64_t address, uint64_t bytes, uint64_t flags, PvrRogueGdMemory* out) {
  SharedPointer<PvrRogueBuffer> bo = SharedPointer<PvrRogueBuffer>::make(allocator_, allocator_);
  if (!bo || bo->create(bytes, flags, false) != GpuStatus::Ok) [[unlikely]] return fail(GdFailure::OutOfMemory);
  const GpuStatus mapped = vm_->map(bo, 0, address, bytes, 0, device_.info(), device_);
  if (mapped != GpuStatus::Ok) [[unlikely]] return fail(mapped == GpuStatus::NoMemory ? GdFailure::OutOfMemory : GdFailure::StateRefused);
  out->bo = static_cast<SharedPointer<PvrRogueBuffer>&&>(bo);
  out->address = address;
  out->bytes = bytes;
  return true;
}

void PvrRogueGraphicsDevice::unmap_memory(PvrRogueGdMemory& memory) {
  if (memory.valid() && vm_) (void)vm_->unmap(memory.address, memory.bytes, device_);
  if (memory.valid() && memory.heap >= 0) va_release(static_cast<HeapId>(memory.heap), memory.address);
  memory = PvrRogueGdMemory();
}

bool PvrRogueGraphicsDevice::initialize() {
  begin_call();
  if (ready_) return true;
  if (!device_.started() || device_.lost()) [[unlikely]] return fail(GdFailure::NotReady);
  core_.info = &device_.info();
  core_.bvnc = device_.bvnc();
  UserCoreFeatures features;
  if (!user_core_features(core_.bvnc, &features)) [[unlikely]] return fail(GdFailure::Unsupported);   // (a core the user-mode tables lack)
  vdm_cam_size_ = features.vdm_cam_size;
  degenerate_culling_ = features.vdm_degenerate_culling;
  pds_target_.dout_ext = false;

  vm_ = SharedPointer<PvrRogueVmContext>::make(allocator_, allocator_);
  if (!vm_ || vm_->create(device_.heap()) != GpuStatus::Ok) [[unlikely]] {
    vm_.reset();
    return fail(GdFailure::OutOfMemory);
  }
  bool ok = true;
  // The end-of-tile programs: the pixel_event PDS code in the EOT static data area, the USC EMITPIX programs for 1..4 targets.
  PdsPixelEvent event;
  event.emit_count = 8;
  PdsProgram eot;
  ok = ok && pds_build_pixel_event(pds_target_, event, &eot) == PdsStatus::Ok;
  if (!ok || eot.code_bytes() > kGdEotBytes) [[unlikely]] {
    release_all();
    return fail(GdFailure::StateRefused);
  }
  eot_data_words_ = eot.data_words;
  ok = eot_code_.put_zeros(eot.code_bytes());
  if (ok) put_words(eot_code_.writable_view(), 0, eot.code_view());
  ok = ok && map_memory_at(kPdsBase, kGpuPage, 0, &static_pds_) && bo_write(*static_pds_.bo, kGdEotOffset, eot_code_.view());
  ByteBuffer programs(allocator_), one(allocator_);
  for (uint32_t t = 1; ok && t <= kGdColourTargets; ++t) {
    ok = usc_build_end_of_tile(t, 0, one) && programs.put_zeros(align_up(programs.size(), 64) - programs.size());
    eot_usc_offsets_[t - 1] = programs.size();
    ok = ok && programs.append(one.view());
  }
  ok = ok && map_memory(HeapId::UscCode, programs.size(), 0, &eot_usc_) && bo_write(*eot_usc_.bo, 0, programs.view());
  for (uint64_t& offset : eot_usc_offsets_) offset += eot_usc_.offset_in(HeapId::UscCode);
  // The arenas.
  ok = ok && map_memory(HeapId::General, kGdGeneralArenaBytes, 0, &general_arena_) && map_memory(HeapId::PdsCodeData, kGdPdsArenaBytes, 0, &pds_arena_);
  // The free list (PM-protected: section 10).
  ok = ok && map_memory(HeapId::General, uint64_t{kGdFreeListMaxPages} * kFreeListEntryBytes, kBoPmFwProtect, &free_list_memory_);
  if (ok) {
    FreeListArgs fa;
    fa.gpu_address = free_list_memory_.address;
    fa.initial_pages = kGdFreeListInitialPages > free_list_min_pages(device_.info()) ? kGdFreeListInitialPages : free_list_min_pages(device_.info());
    fa.max_pages = kGdFreeListMaxPages;
    fa.grow_pages = kGdFreeListGrowPages;
    ok = device_.create_free_list(*vm_, fa, &free_list_) == GpuStatus::Ok || fail(GdFailure::OutOfMemory);
  }
  // The render context: its STATIC_RENDER_CONTEXT stream with every value 0 (the VDM context store / resume programs are not in the document).
  if (ok) {
    ByteBuffer state(allocator_);
    PvrRogueStreamWriter writer(streams::StreamKind::StaticRenderContext, device_.info());
    ok = writer.write(state) == GpuStatus::Ok || fail(GdFailure::StateRefused);
    ContextArgs ca;
    ca.type = ContextType::Render;
    ca.static_context_state = state.view();
    ca.vm = vm_;
    ok = ok && (device_.create_context(ca, &context_) == GpuStatus::Ok || fail(GdFailure::OutOfMemory));
  }
  if (!ok) [[unlikely]] {
    release_all();
    return fail(failure_ == GdFailure::None ? GdFailure::OutOfMemory : failure_);
  }
  ready_ = true;
  return true;
}

void PvrRogueGraphicsDevice::release_all() {
  ObjectCursor cursor;
  for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) unmap_memory(buffers_.element(cursor)->memory);
  for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) unmap_memory(images_.element(cursor)->memory);
  for (bool more = pipelines_.first(&cursor); more; more = pipelines_.next(&cursor)) unmap_memory(pipelines_.element(cursor)->code);
  for (bool more = clear_programs_.first(&cursor); more; more = clear_programs_.next(&cursor)) unmap_memory(clear_programs_.element(cursor)->code);
  buffers_.clear();
  images_.clear();
  pipelines_.clear();
  modules_.clear();
  recorders_.clear();
  clear_programs_.clear();
  for (ClearProgram*& c : clear_) c = nullptr;
  release_hwrt();
  if (context_) (void)device_.destroy_context(context_.get());
  if (free_list_) (void)device_.destroy_free_list(free_list_.get());
  context_.reset();
  free_list_.reset();
  // The firmware cleans the objects up before their memory goes (bounded: a lost device answers at once).
  for (uint32_t i = 0; i < 1000 && device_.started() && device_.gpu_objects().pending_cleanups() != 0; ++i) device_.poll();
  unmap_memory(free_list_memory_);
  unmap_memory(general_arena_);
  unmap_memory(pds_arena_);
  unmap_memory(eot_usc_);
  unmap_memory(static_pds_);
  eot_code_.clear();
  if (vm_) vm_->destroy(device_);
  vm_.reset();
  va_reset();
}

void PvrRogueGraphicsDevice::shutdown() {
  if (!ready_ && !vm_) return;
  if (pending_queue_ != nullptr) (void)wait_idle();
  ready_ = false;
  release_all();
}

g::DeviceInfo PvrRogueGraphicsDevice::info() const {
  g::DeviceInfo d;
  d.name = "PowerVR Rogue";
  d.kind = g::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kGdPushConstantBytes;
  d.features = g::kFeatureInstancing | g::kFeatureMultipleTargets;
  d.limits.vertex_attributes = kGdVertexAttributes;
  d.limits.varyings = 0;
  d.limits.texture_units = 0;
  d.limits.color_targets = kGdColourTargets;
  d.limits.vertex_buffers = kGdVertexBuffers;
  return d;
}

uint64_t PvrRogueGraphicsDevice::gpu_address(const g::IBuffer* buffer) const {
  const PvrRogueGdBuffer* b = owned(buffers_, buffer);
  return b ? b->memory.address : 0;
}
uint64_t PvrRogueGraphicsDevice::gpu_address(const g::IImage* image) const {
  const PvrRogueGdImage* i = owned(images_, image);
  return i ? i->memory.address : 0;
}
bool PvrRogueGraphicsDevice::pipeline_code(const g::IPipeline* pipeline, uint64_t* vertex, uint64_t* fragment) const {
  const PvrRogueGdPipeline* p = owned(pipelines_, pipeline);
  if (p == nullptr) return false;
  *vertex = p->vs_offset;
  *fragment = p->fs_offset;
  return true;
}
uint64_t PvrRogueGraphicsDevice::eot_usc_offset(uint32_t targets) const {
  return targets >= 1 && targets <= kGdColourTargets ? eot_usc_offsets_[targets - 1] : 0;
}

bool PvrRogueGraphicsDevice::read_gpu(uint64_t address, ByteView out) {
  if (!vm_ || out.size() == 0) return false;
  SharedPointer<PvrRogueBuffer> bo;
  uint64_t offset = 0;
  if (!vm_->find(address, out.size(), &bo, &offset)) return false;
  return bo_read(*bo, offset, out);
}

g::IBuffer* PvrRogueGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  begin_call();
  constexpr uint32_t kTaken = g::kBufferVertex | g::kBufferIndex | g::kBufferGpuOnly;
  if (!ready_) [[unlikely]] {
    (void)fail(GdFailure::NotReady);
    return nullptr;
  }
  if (size == 0 || (usage & ~kTaken) != 0) [[unlikely]] {
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  PvrRogueGdBuffer* buffer = buffers_.emplace(allocator_, *this, size);
  if (buffer == nullptr) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  if (!buffer->init() || !map_memory(HeapId::General, size, 0, &buffer->memory)) [[unlikely]] {
    (void)buffers_.erase(buffer);
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  return buffer;
}

void PvrRogueGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  PvrRogueGdBuffer* b = owned(buffers_, buffer);
  if (b == nullptr) return;
  if (pending_queue_ != nullptr) (void)wait_idle();
  unmap_memory(b->memory);
  (void)buffers_.erase(b);
}

g::IImage* PvrRogueGraphicsDevice::create_image(const g::ImageDesc& desc) {
  begin_call();
  if (!ready_) [[unlikely]] {
    (void)fail(GdFailure::NotReady);
    return nullptr;
  }
  const bool colour = desc.format == g::Format::B8G8R8A8Unorm || desc.format == g::Format::R8G8B8A8Unorm;
  const bool depth = desc.format == g::Format::D32Float;
  const uint32_t usage = desc.usage;
  // Linear 2D images of one level, layer and sample, drawn into (colour or depth); no textures.
  const bool shape = desc.extent.width != 0 && desc.extent.height != 0 && desc.extent.width <= kGdMaxDimension && desc.extent.height <= kGdMaxDimension &&
                     desc.mip_levels == 1 && desc.kind == g::TextureKind::Texture2D && desc.layers == 1 && desc.samples <= 1 && !desc.stencil;
  const bool uses = colour ? usage == g::kImageColorAttachment : depth && usage == g::kImageDepthAttachment;
  if (!shape || !uses) [[unlikely]] {
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  PvrRogueGdImage* image = images_.emplace(*this, desc);
  if (image == nullptr) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  uint64_t bytes = uint64_t{desc.extent.width} * desc.extent.height * 4;
  if (depth) {
    // The ZLS stores whole ISP tiles.
    const uint64_t tx = device_.info().value(Feature::TileSizeX, 16), ty = device_.info().value(Feature::TileSizeY, 16);
    bytes = align_up(desc.extent.width, tx) * align_up(desc.extent.height, ty) * 4;
    image->zls_stride = static_cast<uint32_t>(bytes);
  }
  if (!map_memory(HeapId::General, bytes, 0, &image->memory)) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}

void PvrRogueGraphicsDevice::destroy_image(g::IImage* image) {
  PvrRogueGdImage* i = owned(images_, image);
  if (i == nullptr) return;
  if (pending_queue_ != nullptr) (void)wait_idle();
  unmap_memory(i->memory);
  (void)images_.erase(i);
}

g::IShaderModule* PvrRogueGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  begin_call();
  if (!ready_) [[unlikely]] {
    (void)fail(GdFailure::NotReady);
    return nullptr;
  }
  if ((desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) || desc.tgsi == nullptr) [[unlikely]] {
    shader_message_ = "only TGSI vertex and fragment programs";
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  PvrRogueGdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (module == nullptr || !module->text.append(StringView(desc.tgsi).bytes())) [[unlikely]] {
    if (module) (void)modules_.erase(module);
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  // Compiled once to check it (a pipeline compiles it again for its targets).
  gpu::ShaderBinary binary(allocator_);
  gpu::ShaderSource source;
  source.stage = desc.stage == g::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = StringView(module->text.view());
  const UscColourFormat formats[1] = {UscColourFormat::U8888};
  const gpu::ShaderError e = backend_.compile_for_targets(source, gpu::ShaderOptions(), ArrayView<const UscColourFormat>(formats, 1), binary);
  if (e != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = binary.message;
    (void)modules_.erase(module);
    (void)fail(GdFailure::StateRefused);
    return nullptr;
  }
  return module;
}

void PvrRogueGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  PvrRogueGdShaderModule* m = owned(modules_, module);
  if (m != nullptr) (void)modules_.erase(m);
}

g::IPipeline* PvrRogueGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& d) {
  begin_call();
  if (!ready_) [[unlikely]] {
    (void)fail(GdFailure::NotReady);
    return nullptr;
  }
  const PvrRogueGdShaderModule* vm = owned(modules_, d.vertex_shader);
  const PvrRogueGdShaderModule* fm = owned(modules_, d.fragment_shader);
  if (vm == nullptr || fm == nullptr || vm->stage() != g::ShaderStage::Vertex || fm->stage() != g::ShaderStage::Fragment) [[unlikely]] {
    (void)fail(GdFailure::StateRefused);
    return nullptr;
  }
  // What the device does not offer (info()): varyings (the DOUTI coefficient program is not in the document), textures, blending (the destination
  // colour's read is not in the document), the other stages, stencil, depth bias, multisampling and the rest of the optional state.
  const bool plain = d.geometry_shader == nullptr && d.hull_shader == nullptr && d.domain_shader == nullptr && d.stream_output_count == 0 &&
                     d.varying_count == 0 && d.texture_count == 0 && !d.alpha_blend && !d.blend.enable && !d.blend.custom && !d.independent_blend &&
                     !d.multisample && !d.alpha_to_coverage && !d.stencil.enable && !d.back_stencil.enable && !d.separate_back_stencil &&
                     !d.depth_bias.enabled() && d.depth_bias_slope == 0 && d.depth_bias_units == 0 && d.clip_distances == 0 && d.cull_distances == 0 &&
                     !d.conservative && d.fill_mode == g::FillMode::Solid && !d.logic_op_enable && d.line_mode == g::LineMode::Aliased &&
                     !d.vertex_stores && !d.fragment_stores && !d.geometry_stores && !d.tessellation_stores && d.color_target_count >= 1 &&
                     d.color_target_count <= kGdColourTargets && d.attribute_count <= kGdVertexAttributes;
  if (!plain) [[unlikely]] {
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  PvrRogueGdPipeline* p = pipelines_.emplace(allocator_);
  if (p == nullptr) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  auto refuse = [&](GdFailure why, const char* message) -> g::IPipeline* {
    if (message) shader_message_ = message;
    unmap_memory(p->code);
    (void)pipelines_.erase(p);
    (void)fail(why);
    return nullptr;
  };
  // Vertex attributes: Float4 only (the vertex PDS program fetches whole dwords; the defaults of a shorter format's missing components need a
  // fill the program does not make: status file).
  p->strides[0] = d.vertex_stride;
  for (uint32_t s = 1; s < kGdVertexBuffers; ++s) p->strides[s] = d.slot_strides[s];
  for (uint32_t i = 0; i < d.attribute_count; ++i) {
    const g::VertexAttribute& a = d.attributes[i];
    if (a.format != g::VertexFormat::Float4) [[unlikely]] return refuse(GdFailure::Unsupported, "vertex formats other than Float4");
    if (a.slot >= kGdVertexBuffers || a.location >= kGdVertexAttributes || a.offset % 4 != 0 || p->strides[a.slot] % 4 != 0 ||
        p->strides[a.slot] >= 65536) [[unlikely]]
      return refuse(GdFailure::StateRefused, "a vertex attribute the fetch cannot address");
    p->attributes[i] = {a.location, a.offset, a.slot, a.step_rate, a.per_instance};
  }
  p->attribute_count = d.attribute_count;
  p->targets = d.color_target_count;
  // Compile both programs.
  gpu::ShaderSource vsrc, fsrc;
  vsrc.stage = gpu::ShaderBackendStage::Vertex;
  vsrc.text = StringView(vm->text.view());
  fsrc.stage = gpu::ShaderBackendStage::Fragment;
  fsrc.text = StringView(fm->text.view());
  gpu::ShaderOptions fo;
  fo.color_targets = p->targets;
  UscColourFormat formats[kGdColourTargets];
  for (UscColourFormat& f : formats) f = UscColourFormat::U8888;
  if (backend_.compile(vsrc, gpu::ShaderOptions(), p->vs) != gpu::ShaderError::None) [[unlikely]] return refuse(GdFailure::StateRefused, p->vs.message);
  if (backend_.compile_for_targets(fsrc, fo, ArrayView<const UscColourFormat>(formats, p->targets), p->fs) != gpu::ShaderError::None) [[unlikely]]
    return refuse(GdFailure::StateRefused, p->fs.message);
  const uint32_t* vt = p->vs.metadata.target;
  const uint32_t* ft = p->fs.metadata.target;
  if (vt[usc_target::kVaryingSlots] != 0 || ft[usc_target::kCoefficients] != 0) [[unlikely]] return refuse(GdFailure::Unsupported, "varyings");
  if (ft[usc_target::kTextureCount] != 0 || p->fs.metadata.samplers_used != 0) [[unlikely]] return refuse(GdFailure::Unsupported, "textures");
  if (ft[usc_target::kDepthFeedback] != 0 || p->fs.metadata.writes_depth) [[unlikely]] return refuse(GdFailure::Unsupported, "a depth output");
  const gpu::ShaderBinary* binaries[2] = {&p->vs, &p->fs};
  for (const gpu::ShaderBinary* b : binaries)
    for (const gpu::ShaderUniform& u : b->uniforms)
      if (u.kind == gpu::ShaderUniform::Kind::Target || (u.kind == gpu::ShaderUniform::Kind::Constant && uint32_t{u.index} * 16 >= kGdPushConstantBytes))
        [[unlikely]] return refuse(GdFailure::StateRefused, "a uniform outside the push constants");
  for (uint32_t t = 0; t < p->targets; ++t)
    if ((ft[usc_target::kPixelOutputBases] >> (4 * t) & 0xF) != t) [[unlikely]] return refuse(GdFailure::StateRefused, "pixel outputs out of order");
  // Every input the vertex program fetches is fed by an attribute.
  for (uint32_t used = p->vs.metadata.attributes_used; used != 0; used &= used - 1) {
    const uint32_t location = static_cast<uint32_t>(__builtin_ctz(used));
    bool fed = false;
    for (uint32_t i = 0; i < p->attribute_count; ++i) fed |= p->attributes[i].location == location;
    if (!fed || 4 * location + 4 > vt[usc_target::kVertexInputs]) [[unlikely]] return refuse(GdFailure::StateRefused, "a vertex input without an attribute");
  }
  p->passtype = p->fs.metadata.discards ? ta::Passtype::kPunchThrough : ta::Passtype::kOpaque;
  p->depth_test = d.depth_test;
  p->depth_write = d.depth_write;
  p->depth_clip = d.depth_clip;
  // Mesa's table: cull CW when (front is CCW) XOR (cull front), else CCW.
  if (d.cull_mode != g::CullMode::None) {
    const bool ccw = d.front_face == g::FrontFace::CounterClockwise, front = d.cull_mode == g::CullMode::Front;
    p->cull = ccw != front ? ta::Cullmode::kCullCw : ta::Cullmode::kCullCcw;
  }
  // The code: the vertex program, then the fragment program.
  const uint64_t fs_at = align_up(p->vs.code.size(), p->fs.metadata.code_alignment > 64 ? p->fs.metadata.code_alignment : 64);
  ByteBuffer code(allocator_);
  bool ok = code.append(p->vs.code.view()) && code.put_zeros(fs_at - code.size()) && code.append(p->fs.code.view());
  if (!ok || !map_memory(HeapId::UscCode, code.size(), 0, &p->code) || !bo_write(*p->code.bo, 0, code.view())) [[unlikely]]
    return refuse(GdFailure::OutOfMemory, nullptr);
  p->vs_offset = p->code.offset_in(HeapId::UscCode);
  p->fs_offset = p->vs_offset + fs_at;
  return p;
}

void PvrRogueGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  PvrRogueGdPipeline* p = owned(pipelines_, pipeline);
  if (p == nullptr) return;
  if (pending_queue_ != nullptr) (void)wait_idle();
  unmap_memory(p->code);
  (void)pipelines_.erase(p);
}

g::ICommandBuffer* PvrRogueGraphicsDevice::create_command_buffer() {
  begin_call();
  if (!ready_) [[unlikely]] {
    (void)fail(GdFailure::NotReady);
    return nullptr;
  }
  PvrRogueGdCommands* commands = recorders_.emplace(allocator_, kGdPushConstantBytes);
  if (commands == nullptr) [[unlikely]] (void)fail(GdFailure::OutOfMemory);
  return commands;
}

void PvrRogueGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  PvrRogueGdCommands* c = owned(recorders_, commands);
  if (c == nullptr) return;
  if (pending_commands_ == c) (void)wait_idle();
  (void)recorders_.erase(c);
}

bool PvrRogueGraphicsDevice::clear_program(uint32_t targets, const ClearProgram** out) {
  if (clear_[targets - 1] != nullptr) {
    *out = clear_[targets - 1];
    return true;
  }
  ClearProgram* c = clear_programs_.emplace(allocator_);
  if (c == nullptr) [[unlikely]] return fail(GdFailure::OutOfMemory);
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Fragment;
  source.text = StringView(kClearProgram);
  gpu::ShaderOptions options;
  options.color_targets = targets;
  UscColourFormat formats[kGdColourTargets];
  for (UscColourFormat& f : formats) f = UscColourFormat::U8888;
  bool ok = backend_.compile_for_targets(source, options, ArrayView<const UscColourFormat>(formats, targets), c->binary) == gpu::ShaderError::None;
  ok = ok && c->binary.uniforms.count() <= kPdsMaxUploadEntries;
  for (uint32_t t = 0; ok && t < targets; ++t) ok = (c->binary.metadata.target[usc_target::kPixelOutputBases] >> (4 * t) & 0xF) == t;
  if (!ok) [[unlikely]] {
    (void)clear_programs_.erase(c);
    return fail(GdFailure::StateRefused);
  }
  if (!map_memory(HeapId::UscCode, c->binary.code.size(), 0, &c->code) || !bo_write(*c->code.bo, 0, c->binary.code.view())) [[unlikely]] {
    unmap_memory(c->code);
    (void)clear_programs_.erase(c);
    return fail(GdFailure::OutOfMemory);
  }
  c->usc_offset = c->code.offset_in(HeapId::UscCode);
  c->targets = targets;
  clear_[targets - 1] = c;
  *out = c;
  return true;
}

void PvrRogueGraphicsDevice::release_hwrt() {
  if (hwrt_) (void)device_.destroy_hwrt(hwrt_.get());
  hwrt_.reset();
  for (PvrRogueGdMemory& m : hwrt_memory_) unmap_memory(m);
  hwrt_width_ = hwrt_height_ = 0;
  hwrt_region_header_stride_ = 0;
}

bool PvrRogueGraphicsDevice::make_hwrt(uint32_t width, uint32_t height) {
  if (hwrt_ && hwrt_width_ == width && hwrt_height_ == height) return true;
  release_hwrt();
  RtSizingArgs a;
  a.width = width;
  a.height = height;
  a.samples = 1;
  a.layers = 1;
  a.free_list_pages = kGdFreeListMaxPages;
  a.ern42307 = user_mode_enhancement(core_.bvnc, 42307);
  RtSizing s;
  if (!rt_sizing(device_.info(), a, &s)) [[unlikely]] return fail(GdFailure::StateRefused);
  const HeapId rgn = device_.info().has(Quirk::Brn63142) ? HeapId::Rgnhdr : HeapId::General;
  bool ok = map_memory(HeapId::General, s.vheap_rtc_bytes, 0, &hwrt_memory_[0]) && map_memory(HeapId::General, s.tpc_buffer_bytes, 0, &hwrt_memory_[1]);
  for (uint32_t i = 0; ok && i < PvrRogueHwrtSet::kRtData; ++i) {
    ok = map_memory(HeapId::General, s.mlist_bytes, 0, &hwrt_memory_[2 + 3 * i]) && map_memory(HeapId::General, s.macrotile_array_bytes, 0, &hwrt_memory_[3 + 3 * i]) &&
         map_memory(rgn, s.region_header_bytes, 0, &hwrt_memory_[4 + 3 * i]);
  }
  if (!ok) [[unlikely]] {
    release_hwrt();
    return false;
  }
  HwrtArgs h;
  h.geom.tpc_dev_addr = hwrt_memory_[1].address;
  h.geom.tpc_size = static_cast<uint32_t>(s.tpc_size);
  h.geom.tpc_stride = s.tpc_stride;
  h.geom.vheap_table_dev_addr = hwrt_memory_[0].address;
  h.geom.rtc_dev_addr = s.rtc_bytes != 0 ? hwrt_memory_[0].address + s.rtc_offset : 0;
  for (uint32_t i = 0; i < PvrRogueHwrtSet::kRtData; ++i) {
    h.rt[i].pm_mlist_dev_addr = hwrt_memory_[2 + 3 * i].address;
    h.rt[i].macrotile_array_dev_addr = hwrt_memory_[3 + 3 * i].address;
    h.rt[i].region_header_dev_addr = hwrt_memory_[4 + 3 * i].address;
  }
  h.free_lists[0] = free_list_;
  h.layout = {width, height, 1, 1};
  h.isp_merge_lower_x = s.isp_merge_lower_x;
  h.isp_merge_lower_y = s.isp_merge_lower_y;
  h.isp_merge_scale_x = s.isp_merge_scale_x;
  h.isp_merge_scale_y = s.isp_merge_scale_y;
  h.isp_merge_upper_x = s.isp_merge_upper_x;
  h.isp_merge_upper_y = s.isp_merge_upper_y;
  h.region_header_size = s.rgn_header_size;
  if (device_.create_hwrt(h, &hwrt_) != GpuStatus::Ok) [[unlikely]] {
    release_hwrt();
    return fail(GdFailure::OutOfMemory);
  }
  hwrt_width_ = width;
  hwrt_height_ = height;
  hwrt_region_header_stride_ = s.region_header_stride;
  return true;
}

// --- Encoding.

// What the draws of a pass see (the bound state, kept across passes as the interface keeps it).
struct PvrRogueGraphicsDevice::DrawState {
  const PvrRogueGdPipeline* pipeline = nullptr;
  PvrRogueGdBuffer* vertex[kGdVertexBuffers] = {};
  uint64_t vertex_offset[kGdVertexBuffers] = {};
  PvrRogueGdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  ConstByteView constants;
  g::Viewport viewport;
  bool has_viewport = false;
  g::Rect2D scissor;
  bool has_scissor = false;
};

struct PvrRogueGraphicsDevice::Pass {
  PvrRogueGdImage* colour[kGdColourTargets] = {};
  uint32_t targets = 0;
  PvrRogueGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  uint32_t clear[4] = {};
  bool clear_depth = true;
  uint32_t clear_depth_bits = kFloatOne;
  uint32_t draws = 0;
  ArrayView<uint32_t> scissors;   // two words per entry
  uint64_t scissor_table = 0;
  uint32_t scissor_count = 0;
};

class PvrRogueGraphicsDevice::Encoder {
 public:
  explicit Encoder(PvrRogueGraphicsDevice& d) : d_(d), segments_(&general_), geom_(d.allocator_), frag_(d.allocator_) {
    general_.memory = &d.general_arena_;
    pds_.memory = &d.pds_arena_;
  }

  [[nodiscard]] bool begin_pass(Pass& pass, const g::RenderPassBegin& b);
  [[nodiscard]] bool draw(Pass& pass, const DrawState& s, const g::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool end_pass(Pass& pass);
  // Every job submitted, and the arenas cleaned (before the first submit of a pass: called by end_pass).
  uint32_t passes() const { return passes_; }
  PvrRogueQueue* frag_queue() const { return frag_queue_; }
  uint64_t frag_sequence() const { return frag_sequence_; }

 private:
  bool fail(GdFailure why, uint32_t line = __builtin_LINE()) { return d_.fail(why, line); }
  // A PDS program into the PDS arena: data and code (16-byte aligned each); PDS-heap offsets.
  [[nodiscard]] bool place(const PdsProgram& program, uint64_t* data, uint64_t* code);
  // The linked layout of a pixel program: the data segment at the address, the code CODE_OFFSET bytes after it.
  [[nodiscard]] bool place_linked(const PdsProgram& program, uint64_t* address);
  // A uniform block: the words of `binary`'s uniforms from the push constants (or `colour` for the clear program).
  [[nodiscard]] bool uniforms(const gpu::ShaderBinary& binary, ConstByteView constants, uint64_t* address);
  // The data-upload program that DMAs `count` words at `address` into the common store, from 0.
  [[nodiscard]] bool upload(uint64_t address, uint32_t count, uint64_t* data, uint64_t* code, uint32_t* data_bytes, uint32_t* temp_bytes);
  [[nodiscard]] bool zero_block(uint64_t bytes, uint64_t* address);

  PvrRogueGraphicsDevice& d_;
  Arena general_, pds_;
  Segments segments_;
  UniquePointer<PvrRogueCsWriter> writer_;   // the pass's VDM stream (a writer ends with its stream)
  ByteBuffer geom_, frag_;
  uint64_t border_ = 0, dbias_ = 0;
  uint32_t passes_ = 0;
  PvrRogueQueue* frag_queue_ = nullptr;
  uint64_t frag_sequence_ = 0;
};

bool PvrRogueGraphicsDevice::Encoder::zero_block(uint64_t bytes, uint64_t* address) {
  ByteView view;
  return general_.alloc(bytes, 64, &view, address) || fail(GdFailure::TooLarge);
}

bool PvrRogueGraphicsDevice::Encoder::place(const PdsProgram& program, uint64_t* data, uint64_t* code) {
  ByteView dv, cv;
  uint64_t da = 0, ca = 0;
  const uint64_t data_bytes = program.data_words != 0 ? program.data_bytes() : kPdsSizeUnitBytes;
  if (!pds_.alloc(data_bytes, 16, &dv, &da) || !pds_.alloc(program.code_bytes(), 16, &cv, &ca)) [[unlikely]] return fail(GdFailure::TooLarge);
  put_words(dv, 0, program.data_view());
  put_words(cv, 0, program.code_view());
  *data = da - kPdsBase;
  *code = ca - kPdsBase;
  return true;
}

bool PvrRogueGraphicsDevice::Encoder::place_linked(const PdsProgram& program, uint64_t* address) {
  if (program.data_words * 4 > kGdPixelProgramCodeOffset) [[unlikely]] return fail(GdFailure::StateRefused);
  ByteView v;
  uint64_t a = 0;
  if (!pds_.alloc(kGdPixelProgramCodeOffset + program.code_bytes(), 16, &v, &a)) [[unlikely]] return fail(GdFailure::TooLarge);
  put_words(v, 0, program.data_view());
  put_words(v, kGdPixelProgramCodeOffset, program.code_view());
  *address = a - kPdsBase;
  return true;
}

bool PvrRogueGraphicsDevice::Encoder::uniforms(const gpu::ShaderBinary& binary, ConstByteView constants, uint64_t* address) {
  *address = 0;
  const uint64_t count = binary.uniforms.count();
  if (count == 0) return true;
  ByteView v;
  if (!general_.alloc(count * 4, 16, &v, address)) [[unlikely]] return fail(GdFailure::TooLarge);
  uint64_t i = 0;
  for (const gpu::ShaderUniform& u : binary.uniforms) {
    uint32_t word = u.bits;
    if (u.kind == gpu::ShaderUniform::Kind::Constant) {
      const uint64_t byte = uint64_t{u.index} * 16 + uint64_t{u.component & 3u} * 4;
      word = byte + 4 <= constants.size() ? load32(constants, byte) : 0;
    }
    store32(v, i * 4, word);
    ++i;
  }
  return true;
}

bool PvrRogueGraphicsDevice::Encoder::upload(uint64_t address, uint32_t count, uint64_t* data, uint64_t* code, uint32_t* data_bytes,
                                             uint32_t* temp_bytes) {
  PdsUploadEntry entry;
  entry.kind = PdsUploadKind::Dma;
  entry.store = PdsStore::Common;
  entry.offset = 0;
  entry.value = address;
  entry.dwords = count;
  PdsProgram program;
  if (pds_build_data_upload(d_.pds_target_, ArrayView<const PdsUploadEntry>(&entry, 1), nullptr, &program) != PdsStatus::Ok) [[unlikely]]
    return fail(GdFailure::StateRefused);
  *data_bytes = program.data_bytes();
  *temp_bytes = program.temp_bytes();
  return place(program, data, code);
}

bool PvrRogueGraphicsDevice::Encoder::begin_pass(Pass& pass, const g::RenderPassBegin& b) {
  pass = Pass();
  if (b.color_target_count == 0 || b.color_target_count > kGdColourTargets) [[unlikely]] return fail(GdFailure::Unsupported);
  for (uint32_t t = 0; t < b.color_target_count; ++t) {
    g::IImage* image = t == 0 ? b.color : b.extra_colors[t - 1];
    PvrRogueGdImage* i = owned(d_.images_, image);
    if (i == nullptr || !i->colour()) [[unlikely]] return fail(GdFailure::BadPass);
    for (uint32_t u = 0; u < t; ++u)
      if (pass.colour[u] == i) [[unlikely]] return fail(GdFailure::BadPass);
    pass.colour[t] = i;
  }
  for (uint32_t t = b.color_target_count > 1 ? b.color_target_count : 1; t < g::kMaxColorTargets; ++t)
    if (b.extra_colors[t - 1] != nullptr) [[unlikely]] return fail(GdFailure::BadPass);
  pass.targets = b.color_target_count;
  pass.width = pass.colour[0]->extent().width;
  pass.height = pass.colour[0]->extent().height;
  for (uint32_t t = 1; t < pass.targets; ++t)
    if (pass.colour[t]->extent().width != pass.width || pass.colour[t]->extent().height != pass.height) [[unlikely]] return fail(GdFailure::BadPass);
  if (b.depth != nullptr) {
    pass.depth = owned(d_.images_, b.depth);
    if (pass.depth == nullptr || pass.depth->colour() || pass.depth->extent().width != pass.width || pass.depth->extent().height != pass.height) [[unlikely]]
      return fail(GdFailure::BadPass);
  }
  for (uint32_t n = 0; n <= kGdColourTargets; ++n)
    if (b.first_layer[n] != 0 || b.layer_count[n] != 1 || b.level[n] != 0) [[unlikely]] return fail(GdFailure::Unsupported);
  // Keeping the colour contents needs a background program that samples them (textures): not offered.
  if (!b.clear_color) [[unlikely]] return fail(GdFailure::Unsupported);
  pass.clear[0] = bits_of(b.clear_color_value.x);
  pass.clear[1] = bits_of(b.clear_color_value.y);
  pass.clear[2] = bits_of(b.clear_color_value.z);
  pass.clear[3] = bits_of(b.clear_color_value.w);
  pass.clear_depth = b.clear_depth;
  pass.clear_depth_bits = bits_of(b.clear_depth_value);
  // The HWRT data set of the pass's size (made again for another size, once the jobs that use the old one are done).
  if (d_.hwrt_ && (d_.hwrt_width_ != pass.width || d_.hwrt_height_ != pass.height)) {
    if (frag_queue_ != nullptr && frag_queue_->fences().wait(frag_sequence_, 0) != driver::FenceStatus::Done) {
      d_.pending_queue_ = frag_queue_;
      d_.pending_sequence_ = frag_sequence_;
      if (!d_.wait_idle()) [[unlikely]] return fail(GdFailure::JobFailed);
    }
  }
  if (!d_.make_hwrt(pass.width, pass.height)) [[unlikely]] return false;
  // The scissor table.
  ByteView table;
  if (!general_.alloc(uint64_t{kScissorEntries} * 8, 64, &table, &pass.scissor_table)) [[unlikely]] return fail(GdFailure::TooLarge);
  pass.scissors = words_of(table);
  writer_ = UniquePointer<PvrRogueCsWriter>::make(d_.allocator_, CsKind::Vdm, segments_);
  if (!writer_) [[unlikely]] return fail(GdFailure::OutOfMemory);
  const CsStatus begun = writer_->begin();
  if (begun != CsStatus::Ok) [[unlikely]] return fail(begun == CsStatus::NoMemory ? GdFailure::TooLarge : GdFailure::StateRefused);
  return true;
}

bool PvrRogueGraphicsDevice::Encoder::draw(Pass& pass, const DrawState& s, const g::RecordedCommand& c, bool indexed) {
  if (s.pipeline == nullptr) [[unlikely]] return fail(GdFailure::BadDraw);
  if (c.count == 0 || c.instance_count == 0) return true;   // (nothing to draw)
  const PvrRogueGdPipeline& p = *s.pipeline;
  if (p.targets > pass.targets) [[unlikely]] return fail(GdFailure::BadDraw);
  GdDrawRecord record;

  // The index list (vertex indices then count from 0: the first vertex and the base vertex go into the attribute addresses).
  VdmIndexList list;
  list.topology = csb::vdmctrl::PrimitiveTopology::kTriList;
  list.index_count = c.count;
  list.instance_count = c.instance_count;
  list.degenerate_cull = d_.degenerate_culling_;
  int64_t base_vertex = c.first;
  if (indexed) {
    if (s.index == nullptr) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t size = s.index_type == g::IndexType::Uint16 ? 2 : 4;
    const uint64_t length = s.index->size();
    if (s.index_offset > length || s.index_offset % size != 0 || uint64_t{c.first} + c.count > (length - s.index_offset) / size) [[unlikely]]
      return fail(GdFailure::BadDraw);
    list.indexed = true;
    list.index_size = size == 2 ? csb::vdmctrl::IndexSize::kB16 : csb::vdmctrl::IndexSize::kB32;
    list.index_address = s.index->memory.address + s.index_offset + uint64_t{c.first} * size;
    base_vertex = c.vertex_offset;
  }

  // The vertex PDS program: one DDMAD per attribute.
  PdsVertex vertex;
  vertex.attribute_count = p.attribute_count;
  for (uint32_t i = 0; i < p.attribute_count; ++i) {
    const GdAttribute& a = p.attributes[i];
    const PvrRogueGdBuffer* b = s.vertex[a.slot];
    if (b == nullptr || s.vertex_offset[a.slot] > b->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t stride = p.strides[a.slot];
    const int64_t element = a.per_instance ? int64_t{c.first_instance} : base_vertex;
    const int64_t at = static_cast<int64_t>(b->memory.address + s.vertex_offset[a.slot] + a.offset) + element * static_cast<int64_t>(stride);
    if (!indexed && !a.per_instance) {
      // A plain draw reads elements first .. first + count - 1: inside the buffer.
      const uint64_t last = s.vertex_offset[a.slot] + a.offset + (uint64_t{c.first} + c.count - 1) * stride + 16;
      if (last > b->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    }
    if (at < static_cast<int64_t>(kHeaps[0].base)) [[unlikely]] return fail(GdFailure::BadDraw);
    PdsVertexAttribute& v = vertex.attributes[i];
    v.address = static_cast<uint64_t>(at);
    v.stride = static_cast<uint32_t>(stride);
    v.dwords = 4;
    v.reg = 4 * a.location;
    v.per_instance = a.per_instance;
    v.divisor = a.step_rate;
  }
  vertex.task.usc_offset = p.vs_offset;
  vertex.task.temps = p.vs.metadata.target[usc_target::kTemporaries];
  PdsProgram vp;
  if (pds_build_vertex(d_.pds_target_, vertex, &vp) != PdsStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused);
  uint64_t vdata = 0, vcode = 0;
  if (!place(vp, &vdata, &vcode)) [[unlikely]] return false;
  record.vertex_data = vdata + kPdsBase;
  record.vertex_code = vcode + kPdsBase;

  // The shared registers of both programs.
  uint64_t vs_words = 0, fs_words = 0;
  if (!uniforms(p.vs, s.constants, &vs_words) || !uniforms(p.fs, s.constants, &fs_words)) [[unlikely]] return false;
  record.vs_uniforms = vs_words;
  record.fs_uniforms = fs_words;
  const uint32_t vs_shared = static_cast<uint32_t>(p.vs.uniforms.count()), fs_shared = static_cast<uint32_t>(p.fs.uniforms.count());
  uint64_t vs_up_data = 0, vs_up_code = 0, fs_up_data = 0, fs_up_code = 0;
  uint32_t vs_up_bytes = 0, vs_up_temps = 0, fs_up_bytes = 0, fs_up_temps = 0;
  if (vs_shared != 0 && !upload(vs_words, vs_shared, &vs_up_data, &vs_up_code, &vs_up_bytes, &vs_up_temps)) [[unlikely]] return false;
  if (fs_shared != 0 && !upload(fs_words, fs_shared, &fs_up_data, &fs_up_code, &fs_up_bytes, &fs_up_temps)) [[unlikely]] return false;
  if (vs_shared != 0) record.vs_upload_data = vs_up_data + kPdsBase, record.vs_upload_code = vs_up_code + kPdsBase;
  if (fs_shared != 0) record.fs_upload_data = fs_up_data + kPdsBase, record.fs_upload_code = fs_up_code + kPdsBase;

  // The fragment program's kick.
  PdsUscTask ftask;
  ftask.usc_offset = p.fs_offset;
  ftask.temps = p.fs.metadata.target[usc_target::kTemporaries];
  PdsProgram kick;
  if (pds_build_kick_usc(d_.pds_target_, ftask, &kick) != PdsStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused);
  uint64_t pixel = 0;
  if (!place_linked(kick, &pixel)) [[unlikely]] return false;
  record.pixel_program = pixel + kPdsBase;

  // The scissor (the whole target when none is set), as an entry of the pass's table.
  int64_t x0 = 0, y0 = 0, x1 = pass.width, y1 = pass.height;
  if (s.has_scissor) {
    x0 = s.scissor.x, y0 = s.scissor.y;
    x1 = x0 + s.scissor.width, y1 = y0 + s.scissor.height;
  }
  x0 = x0 < 0 ? 0 : x0 > pass.width ? pass.width : x0;
  y0 = y0 < 0 ? 0 : y0 > pass.height ? pass.height : y0;
  x1 = x1 < x0 ? x0 : x1 > pass.width ? pass.width : x1;
  y1 = y1 < y0 ? y0 : y1 > pass.height ? pass.height : y1;
  uint32_t sw[2] = {};
  bool ok = csb::set(ArrayView<uint32_t>(sw, 1), csb::ipf::ScissorWord0::scw0_xmin, static_cast<uint64_t>(x0)) &&
            csb::set(ArrayView<uint32_t>(sw, 1), csb::ipf::ScissorWord0::scw0_xmax, static_cast<uint64_t>(x1)) &&
            csb::set(ArrayView<uint32_t>(sw + 1, 1), csb::ipf::ScissorWord1::scw1_ymin, static_cast<uint64_t>(y0)) &&
            csb::set(ArrayView<uint32_t>(sw + 1, 1), csb::ipf::ScissorWord1::scw1_ymax, static_cast<uint64_t>(y1));
  if (!ok) [[unlikely]] return fail(GdFailure::StateRefused);
  uint32_t scissor = pass.scissor_count;
  if (scissor != 0 && pass.scissors[2 * (scissor - 1)] == sw[0] && pass.scissors[2 * (scissor - 1) + 1] == sw[1]) {
    --scissor;   // (the same as the last one)
  } else {
    if (scissor >= kScissorEntries) [[unlikely]] return fail(GdFailure::TooLarge);
    pass.scissors[2 * scissor] = sw[0];
    pass.scissors[2 * scissor + 1] = sw[1];
    ++pass.scissor_count;
  }
  record.scissor_index = scissor;

  // The PPP state.
  const bool depth = pass.depth != nullptr;
  PppState st;
  uint32_t w[1] = {};
  auto word = [&]() { w[0] = 0; return ArrayView<uint32_t>(w, 1); };
  ArrayView<uint32_t> v = word();
  ok = csb::set(v, ta::StateIspctl::scenable, 1);
  st.ispctl_present = true;
  st.ispctl = w[0];
  v = word();
  ok = ok && csb::set(v, ta::StateIspa::objtype, ta::Objtype::kTriangle) && csb::set(v, ta::StateIspa::passtype, p.passtype);
  ok = ok && csb::set(v, ta::StateIspa::dwritedisable, depth && p.depth_write ? 0 : 1);
  ok = ok && csb::set(v, ta::StateIspa::dcmpmode, depth && p.depth_test ? ta::Cmpmode::kLessOrEqual : ta::Cmpmode::kAlways);
  st.ispa_front_present = true;
  st.ispa_front = w[0];
  st.dbsc_present = true;
  st.depth_bias_index = 0;
  st.scissor_index = static_cast<uint16_t>(scissor);
  st.pds_state_ptr0_present = true;
  v = word();
  ok = ok && csb::set_address(v, ta::StatePdsShaderbase::addr, pixel);
  st.pds_shaderbase = w[0];
  v = word();
  ok = ok && (fs_shared == 0 || csb::set_address(v, ta::StatePdsTexunicodebase::addr, fs_up_code));
  st.pds_texunicodebase = w[0];
  v = word();
  ok = ok && csb::set_bytes(v, ta::StatePdsSizeinfo1::pds_uniformsize, fs_up_bytes) && csb::set_bytes(v, ta::StatePdsSizeinfo1::pds_tempsize, fs_up_temps);
  st.pds_sizeinfo1 = w[0];
  v = word();
  ok = ok && csb::set_bytes(v, ta::StatePdsSizeinfo2::usc_sharedsize, uint64_t{fs_shared} * 4) && csb::set(v, ta::StatePdsSizeinfo2::pds_tri_merge_disable, 1);
  st.pds_sizeinfo2 = w[0];
  if (fs_shared != 0) {
    v = word();
    ok = ok && csb::set_address(v, ta::StatePdsUniformdatabase::addr, fs_up_data);
    st.pds_uniformdatabase_present = true;
    st.pds_uniformdatabase = w[0];
  }
  PppViewport vp_bits;
  if (s.has_viewport) {
    vp_bits = {bits_of(s.viewport.x), bits_of(s.viewport.y), bits_of(s.viewport.width), bits_of(s.viewport.height), bits_of(s.viewport.min_depth),
               bits_of(s.viewport.max_depth)};
  } else {
    vp_bits = {kFloatZero, kFloatZero, f32::from_uint(pass.width), f32::from_uint(pass.height), kFloatZero, kFloatOne};
  }
  st.viewport_count = 1;
  st.viewports[0] = ppp_viewport_words(vp_bits);
  st.wclamp_present = true;
  v = word();
  ok = ok && csb::set(v, ta::OutputSel::vtxsize, p.vs.metadata.target[usc_target::kVertexOutputs]);
  st.output_select_present = true;
  st.output_select = w[0];
  for (uint32_t k = 0; k < 3; ++k) st.varying_present[k] = true;   // (no varyings: every word 0)
  v = word();
  ok = ok && csb::set(v, ta::StatePppCtrl::cullmode, p.cull) && csb::set(v, ta::StatePppCtrl::wclampen, 1) &&
       csb::set(v, ta::StatePppCtrl::drawclippededges, 1) &&
       csb::set(v, ta::StatePppCtrl::clip_mode, p.depth_clip ? ta::ClipMode::kFrontRear : ta::ClipMode::kNoFrontOrRear);
  st.ppp_ctrl_present = true;
  st.ppp_ctrl = w[0];
  if (!ok) [[unlikely]] return fail(GdFailure::StateRefused);
  ByteView ppp_view;
  uint64_t ppp_address = 0;
  if (!general_.alloc(uint64_t{kPppStateMaxWords + 1} * 4, 16, &ppp_view, &ppp_address)) [[unlikely]] return fail(GdFailure::TooLarge);
  uint32_t ppp_words = 0;
  if (encode_ppp_state(st, words_of(ppp_view), &ppp_words) != CsStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused);
  record.ppp_block = ppp_address;
  record.ppp_words = ppp_words;

  // The VDM blocks: PPP state, the vertex shader's shared registers, the vertex state, the index list.
  CsBlock block;
  CsStatus cs = encode_ppp_state_update(ppp_address, ppp_words, &block);
  cs = cs == CsStatus::Ok ? writer_->emit(block) : cs;
  if (cs == CsStatus::Ok && vs_shared != 0) {
    VdmPdsState pds;
    pds.usc_common_bytes = vs_shared * 4;
    pds.pds_temp_bytes = vs_up_temps;
    pds.pds_data_bytes = vs_up_bytes;
    pds.pds_data_address = vs_up_data;
    pds.pds_code_address = vs_up_code;
    pds.sd_type = csb::vdmctrl::SdType::kPds;
    cs = encode_pds_state_update(pds, &block);
    cs = cs == CsStatus::Ok ? writer_->emit(block) : cs;
  }
  if (cs == CsStatus::Ok) {
    VdmState vs;
    vs.vs_data_present = true;
    vs.vs_pds_data_address = vdata;
    vs.vs_other_present = true;
    vs.vs_pds_code_address = vcode;
    vs.vs_output_bytes = p.vs.metadata.target[usc_target::kVertexOutputs] * 4;
    vertex_cam_size(*d_.core_.info, d_.vdm_cam_size_, p.vs.metadata.target[usc_target::kVertexOutputs], &vs.cam_size, &vs.vs_max_instances);
    vs.vs_usc_unified_bytes = p.vs.metadata.target[usc_target::kVertexInputs] * 4;
    vs.vs_pds_temp_bytes = vp.temp_bytes();
    vs.vs_pds_data_bytes = vp.data_bytes();
    cs = encode_vdm_state_update(vs, &block);
    cs = cs == CsStatus::Ok ? writer_->emit(block) : cs;
  }
  if (cs == CsStatus::Ok) {
    cs = encode_index_list(list, d_.degenerate_culling_, &block);
    cs = cs == CsStatus::Ok ? writer_->emit(block) : cs;
  }
  if (cs != CsStatus::Ok) [[unlikely]] return fail(cs == CsStatus::NoMemory ? GdFailure::TooLarge : GdFailure::StateRefused);
  ++pass.draws;
  d_.last_draw_ = record;
  return true;
}

bool PvrRogueGraphicsDevice::Encoder::end_pass(Pass& pass) {
  if (!writer_) [[unlikely]] return fail(GdFailure::BadPass);
  const CsStatus ended = writer_->terminate();
  if (ended != CsStatus::Ok) [[unlikely]] return fail(ended == CsStatus::NoMemory ? GdFailure::TooLarge : GdFailure::StateRefused);
  if (border_ == 0 && (!zero_block(256, &border_) || !zero_block(64, &dbias_))) [[unlikely]] return false;
  GdPassRecord record;
  record.vdm_stream = writer_->start_address();
  record.scissor_table = pass.scissor_table;
  record.width = pass.width;
  record.height = pass.height;
  record.targets = pass.targets;
  record.draws = pass.draws;

  FragmentJobDesc f;
  f.width = pass.width;
  f.height = pass.height;
  f.scissor_table = pass.scissor_table;
  f.depth_bias_table = dbias_;
  f.border_colour_table = border_;
  f.colour_targets = pass.targets;
  f.pixel_output_registers = pass.targets == 1 ? 1 : pass.targets == 2 ? 2 : 4;
  PdsPixelEvent event;
  event.emit_count = 8;
  for (uint32_t t = 0; t < pass.targets; ++t) {
    ColourTargetDesc& ct = f.colour[t];
    ct.address = pass.colour[t]->memory.address;
    ct.width = pass.width;
    ct.height = pass.height;
    ct.stride_pixels = pass.width;
    ct.packmode = csb::pbestate::Packmode::kU8u8u8u8;
    if (pass.colour[t]->format() == g::Format::B8G8R8A8Unorm) {
      ct.swizzle[0] = 2, ct.swizzle[1] = 1, ct.swizzle[2] = 0, ct.swizzle[3] = 3;
    }
    ct.norm = true;
    ct.source_8bit = true;
    ct.source_register = t;
    ct.mrt_index = t;
    uint32_t state[2] = {};
    if (!pbe_state_words(d_.core_, ct, state)) [[unlikely]] return fail(GdFailure::StateRefused);
    event.emit_words[t] = uint64_t{state[0]} | uint64_t{state[1]} << 32;
  }
  if (pass.depth != nullptr) {
    DepthTargetDesc& z = f.depth;
    z.present = true;
    z.address = pass.depth->memory.address;
    z.format = DepthFormat::F32;
    z.width = pass.width;
    z.height = pass.height;
    z.load = !pass.clear_depth;
    z.store = true;
    z.clear_bits = pass.clear_depth_bits;
    z.zls_stride = pass.depth->zls_stride;
  }
  // The background object: the clear program, its colour uploaded into its shared registers.
  const ClearProgram* clear = nullptr;
  if (!d_.clear_program(pass.targets, &clear)) [[unlikely]] return false;
  PdsUploadEntry entries[kPdsMaxUploadEntries];
  uint32_t n = 0;
  for (const gpu::ShaderUniform& u : clear->binary.uniforms) {
    entries[n].kind = PdsUploadKind::Word32;
    entries[n].store = PdsStore::Common;
    entries[n].offset = n;
    entries[n].value = u.kind == gpu::ShaderUniform::Kind::Constant && u.index == 0 ? pass.clear[u.component & 3u] : u.bits;
    ++n;
  }
  PdsProgram upload_program, kick;
  PdsUscTask task;
  task.usc_offset = clear->usc_offset;
  task.temps = clear->binary.metadata.target[usc_target::kTemporaries];
  if (pds_build_data_upload(d_.pds_target_, ArrayView<const PdsUploadEntry>(entries, n), nullptr, &upload_program) != PdsStatus::Ok ||
      pds_build_kick_usc(d_.pds_target_, task, &kick) != PdsStatus::Ok) [[unlikely]]
    return fail(GdFailure::StateRefused);
  uint64_t up_data = 0, up_code = 0, bg_pixel = 0;
  if (!place(upload_program, &up_data, &up_code) || !place_linked(kick, &bg_pixel)) [[unlikely]] return false;
  f.background.pixel_program = bg_pixel;
  f.background.upload_code = up_code;
  f.background.upload_data = up_data;
  f.background.upload_data_bytes = upload_program.data_bytes();
  f.background.upload_temp_bytes = upload_program.temp_bytes();
  f.background.shared_bytes = n * 4;
  record.background_pixel = bg_pixel + kPdsBase;
  record.background_upload_code = up_code + kPdsBase;
  record.background_upload_data = up_data + kPdsBase;
  // The end-of-tile program: its code in the EOT area, this pass's PBE words and EMITPIX program in its data.
  event.task.usc_offset = d_.eot_usc_offset(pass.targets);
  event.task.temps = 0;
  PdsProgram eot;
  if (pds_build_pixel_event(d_.pds_target_, event, &eot) != PdsStatus::Ok || eot.code_bytes() != d_.eot_code_.size()) [[unlikely]]
    return fail(GdFailure::StateRefused);
  for (uint32_t i = 0; i < eot.code_words; ++i)
    if (load32(d_.eot_code_.view(), uint64_t{i} * 4) != eot.code[i]) [[unlikely]] return fail(GdFailure::StateRefused);
  ByteView ev;
  uint64_t eot_data = 0;
  if (!pds_.alloc(eot.data_bytes(), 16, &ev, &eot_data)) [[unlikely]] return fail(GdFailure::TooLarge);
  put_words(ev, 0, eot.data_view());
  f.end_of_tile.data = eot_data - kPdsBase;
  f.end_of_tile.data_bytes = eot.data_bytes();
  f.end_of_tile.temp_stride_bytes = eot.temp_bytes();
  f.end_of_tile.shared_bytes = kEotSharedRegisters * 4;
  record.end_of_tile_data = eot_data;
  // (partial_render_background stays empty: a resumed partial render must load the tiles, which needs texture sampling: status file)

  GeometryJobDesc gj;
  gj.vdm_stream = writer_->start_address();
  gj.border_colour_table = border_;
  // (TE_PSG region_stride steps between layers in 4 KiB units; with one layer it is not used, and the stride rounded up to the unit says the same)
  gj.region_header_stride = align_up(d_.hwrt_region_header_stride_, 4096);
  if (write_geometry_stream(d_.core_, gj, geom_) != GpuStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused);
  if (write_fragment_stream(d_.core_, f, frag_) != GpuStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused);

  // Everything the jobs read is written: clean it for the device, then submit the pair (serialised after the previous pass's fragment job, which
  // used the same render-target data).
  general_.clean();
  pds_.clean();
  JobDependency after;
  JobDesc jobs[2];
  jobs[0].type = JobType::Geometry;
  jobs[0].flags = job_flags::kGeomFirst | job_flags::kGeomLast;
  jobs[0].stream = geom_.view();
  if (frag_queue_ != nullptr) {
    after.context = d_.context_;
    after.queue = QueueKind::Fragment;
    after.sequence = frag_sequence_;
    jobs[0].dependencies = ArrayView<const JobDependency>(&after, 1);
  }
  jobs[1].type = JobType::Fragment;
  jobs[1].flags = pass.depth != nullptr ? job_flags::kFragDepthBuffer : 0;
  jobs[1].stream = frag_.view();
  for (JobDesc& job : jobs) {
    job.context = d_.context_;
    job.hwrt = d_.hwrt_;
  }
  SubmittedJob out[2];
  uint32_t submitted = 0;
  const GpuStatus s = d_.device_.submit(ArrayView<const JobDesc>(jobs, 2), ArrayView<SubmittedJob>(out, 2), &submitted);
  if (submitted == 2) {
    frag_queue_ = out[1].queue;
    frag_sequence_ = out[1].sequence;
  } else if (submitted == 1) {
    // (the geometry job went alone: its sequence number is what a wait can follow)
    frag_queue_ = out[0].queue;
    frag_sequence_ = out[0].sequence;
  }
  d_.jobs_ += submitted;
  if (s != GpuStatus::Ok) [[unlikely]] return fail(s == GpuStatus::Lost ? GdFailure::JobFailed : GdFailure::SubmitRefused);
  ++passes_;
  d_.last_pass_ = record;
  return true;
}

bool PvrRogueGraphicsDevice::submit_start(g::ICommandBuffer* commands) {
  begin_call();
  PvrRogueGdCommands* recording = owned(recorders_, commands);
  if (!ready_) [[unlikely]] return fail(GdFailure::NotReady);
  if (recording == nullptr || !recording->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  if (pending_queue_ != nullptr) [[unlikely]] return fail(GdFailure::Busy);
  if (device_.lost()) [[unlikely]] return fail(GdFailure::JobFailed);
  Encoder e(*this);
  DrawState s;
  Pass pass;
  bool in_pass = false;
  uint32_t draws = 0;
  bool ok = true;
  for (const g::RecordedCommand c : recording->commands()) {
    switch (c.type) {
      case g::RecordedCommand::Type::BeginRenderPass:
        if (in_pass) [[unlikely]] ok = fail(GdFailure::BadPass);
        else ok = e.begin_pass(pass, c.pass);
        in_pass = true;
        break;
      case g::RecordedCommand::Type::EndRenderPass:
        if (!in_pass) [[unlikely]] ok = fail(GdFailure::BadPass);
        else ok = e.end_pass(pass);
        draws += pass.draws;
        in_pass = false;
        s.has_viewport = s.has_scissor = false;
        break;
      case g::RecordedCommand::Type::BindPipeline:
        s.pipeline = owned(pipelines_, c.pipeline);
        if (s.pipeline == nullptr && c.pipeline != nullptr) [[unlikely]] ok = fail(GdFailure::BadDraw);
        break;
      case g::RecordedCommand::Type::BindVertexBuffer:
        if (c.unit >= kGdVertexBuffers) [[unlikely]] {
          ok = fail(GdFailure::BadDraw);
          break;
        }
        s.vertex[c.unit] = owned(buffers_, c.buffer);
        s.vertex_offset[c.unit] = c.offset;
        break;
      case g::RecordedCommand::Type::BindIndexBuffer:
        s.index = owned(buffers_, c.buffer);
        s.index_offset = c.offset;
        s.index_type = c.index_type;
        break;
      case g::RecordedCommand::Type::PushConstants: s.constants = recording->constants().subview(c.constants_offset, c.constants_size); break;
      case g::RecordedCommand::Type::SetViewport:
        s.viewport = c.viewport;
        s.has_viewport = true;
        break;
      case g::RecordedCommand::Type::SetScissor:
        s.scissor = c.scissor;
        s.has_scissor = true;
        break;
      case g::RecordedCommand::Type::SetTopology:
        if (c.topology != g::PrimitiveTopology::TriangleList) [[unlikely]] ok = fail(GdFailure::Unsupported);
        break;
      case g::RecordedCommand::Type::Draw:
      case g::RecordedCommand::Type::DrawIndexed:
        if (!in_pass) [[unlikely]] ok = fail(GdFailure::BadDraw);
        else ok = e.draw(pass, s, c, c.type == g::RecordedCommand::Type::DrawIndexed);
        break;
      default: ok = fail(GdFailure::Unsupported); break;
    }
    if (!ok) [[unlikely]] break;
  }
  if (ok && in_pass) [[unlikely]] ok = fail(GdFailure::BadPass);   // (a pass that was never ended)
  last_passes_ = e.passes();
  last_draws_ = draws;
  // What was submitted is waited for, also after a failure.
  pending_queue_ = e.frag_queue();
  pending_sequence_ = e.frag_sequence();
  pending_commands_ = pending_queue_ != nullptr ? commands : nullptr;
  if (!ok) [[unlikely]] {
    const GdFailure why = failure_;
    const uint32_t line = failure_line_;
    (void)wait_idle();
    failure_ = why;
    failure_line_ = line;
    return false;
  }
  return true;
}

bool PvrRogueGraphicsDevice::wait_idle() {
  if (pending_queue_ == nullptr) return true;
  PvrRogueQueue* queue = pending_queue_;
  const uint64_t sequence = pending_sequence_;
  pending_queue_ = nullptr;
  pending_commands_ = nullptr;
  driver::FenceStatus status = driver::FenceStatus::TimedOut;
  for (uint64_t waited = 0; waited < kGdWaitUs && status == driver::FenceStatus::TimedOut; waited += kPollWaitUs) {
    device_.poll();
    status = queue->fences().wait(sequence, device_.interrupt_driven() ? kPollWaitUs : 0);
  }
  if (status != driver::FenceStatus::Done) [[unlikely]] return fail(GdFailure::JobFailed);
  return true;
}

bool PvrRogueGraphicsDevice::submit_finish(g::ICommandBuffer* commands) {
  if (pending_queue_ == nullptr) return failure_ == GdFailure::None;
  if (pending_commands_ != commands) [[unlikely]] return fail(GdFailure::NotRecorded);
  return wait_idle();
}

bool PvrRogueGraphicsDevice::submit(g::ICommandBuffer* commands) { return submit_start(commands) && submit_finish(commands); }

bool PvrRogueGraphicsDevice::present(g::IImage* image) {
  (void)image;
  begin_call();
  return fail(GdFailure::Unsupported);   // (the SoC's display controller scans out; the GPU has no display engine)
}

}  // namespace hardware::pvr_rogue

#endif  // defined(PVR_ROGUE_GRAPHICS_DEVICE)
