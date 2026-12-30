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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7VideoEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7L3.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7State.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint32_t kTileRows = 32;
constexpr uint32_t kRenderSetupBytes = 4096;

uint64_t page_round(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }
uint32_t round_up(uint32_t value, uint32_t to) { return (value + to - 1u) / to * to; }

}  // namespace

const char* gen7_video_failure_name(Gen7VideoFailure failure) {
  switch (failure) {
    case Gen7VideoFailure::None: return "none";
    case Gen7VideoFailure::NotReady: return "not ready";
    case Gen7VideoFailure::OutOfMemory: return "out of memory";
    case Gen7VideoFailure::TooLarge: return "too large";
    case Gen7VideoFailure::SubmitRefused: return "submission refused";
    case Gen7VideoFailure::JobFailed: return "job failed";
    case Gen7VideoFailure::Refused: return "refused";
  }
  return "?";
}

// ---------------------------------------------------------------------------------------------------------- the NV12 surfaces

bool gen7_nv12_layout(uint32_t width, uint32_t height, Gen7Nv12Layout* out) {
  if (width == 0 || height == 0 || width > mfx::kMaxDimension || height > mfx::kMaxDimension || (width & 1u) != 0 || (height & 1u) != 0) [[unlikely]]
    return false;
  Gen7Nv12Layout l;
  l.width = width;
  l.height = height;
  l.pitch = round_up(width, mfx::kYTileWidth);
  l.chroma_row = round_up(height, kTileRows);
  l.chroma_rows = round_up(height / 2u, kTileRows);
  l.bytes = uint64_t{l.pitch} * (l.chroma_row + l.chroma_rows);
  *out = l;
  return true;
}

MfxSurface gen7_nv12_surface(const Gen7Nv12Layout& layout, uint32_t address) {
  MfxSurface s;
  s.address = address;
  s.width = layout.width;
  s.height = layout.height;
  s.pitch = layout.pitch;
  s.format = mfx::kFormatPlanar420;
  s.interleave_chroma = true;
  s.cb_row = layout.chroma_row;
  s.cr_row = 0;
  return s;
}

namespace {

// Whether the planes hold the lines the walk touches: luma `lines` of `width`, chroma `lines / 2`... of `width / 2`.
bool planes_fit(const Gen7Nv12Layout& l, uint64_t y_size, uint32_t y_stride, uint64_t u_size, uint32_t u_stride, uint64_t v_size, uint32_t v_stride) {
  const uint32_t cw = l.width / 2u, ch = l.height / 2u;
  if (y_stride < l.width || u_stride < cw || v_stride < cw) [[unlikely]] return false;
  return uint64_t{y_stride} * (l.height - 1u) + l.width <= y_size && uint64_t{u_stride} * (ch - 1u) + cw <= u_size &&
         uint64_t{v_stride} * (ch - 1u) + cw <= v_size;
}

bool walk_ok(const Gen7Nv12Layout& l, uint64_t tiled_size, uint32_t first, uint32_t step) {
  return l.width != 0 && l.height != 0 && l.bytes <= tiled_size && (step == 1u || step == 2u) && first < step;
}

}  // namespace

bool gen7_detile_nv12(ConstByteView tiled, const Gen7Nv12Layout& l, bool swizzle, const Gen7Plane& y, const Gen7Plane& u, const Gen7Plane& v,
                      uint32_t first, uint32_t step) {
  if (!walk_ok(l, tiled.size(), first, step) || !planes_fit(l, y.bytes.size(), y.stride, u.bytes.size(), u.stride, v.bytes.size(), v.stride)) [[unlikely]]
    return false;
  for (uint32_t row = first; row < l.height; row += step) {
    ByteView line = y.bytes.subview(uint64_t{row} * y.stride, l.width);
    for (uint32_t x = 0; x < l.width; ++x) line[x] = tiled[gen7_y_tile_offset(l.pitch, x, row, swizzle)];
  }
  const uint32_t cw = l.width / 2u, ch = l.height / 2u;
  for (uint32_t row = first; row < ch; row += step) {
    ByteView ul = u.bytes.subview(uint64_t{row} * u.stride, cw);
    ByteView vl = v.bytes.subview(uint64_t{row} * v.stride, cw);
    const uint32_t surface_row = l.chroma_row + row;
    for (uint32_t x = 0; x < cw; ++x) {
      ul[x] = tiled[gen7_y_tile_offset(l.pitch, 2u * x, surface_row, swizzle)];
      vl[x] = tiled[gen7_y_tile_offset(l.pitch, 2u * x + 1u, surface_row, swizzle)];
    }
  }
  return true;
}

bool gen7_tile_nv12(ByteView tiled, const Gen7Nv12Layout& l, bool swizzle, ConstByteView y, uint32_t y_stride, ConstByteView u, uint32_t u_stride,
                    ConstByteView v, uint32_t v_stride, uint32_t first, uint32_t step) {
  if (!walk_ok(l, tiled.size(), first, step) || !planes_fit(l, y.size(), y_stride, u.size(), u_stride, v.size(), v_stride)) [[unlikely]] return false;
  for (uint32_t row = first; row < l.height; row += step) {
    const ConstByteView line = y.subview(uint64_t{row} * y_stride, l.width);
    for (uint32_t x = 0; x < l.width; ++x) tiled[gen7_y_tile_offset(l.pitch, x, row, swizzle)] = line[x];
  }
  const uint32_t cw = l.width / 2u, ch = l.height / 2u;
  for (uint32_t row = first; row < ch; row += step) {
    const ConstByteView ul = u.subview(uint64_t{row} * u_stride, cw);
    const ConstByteView vl = v.subview(uint64_t{row} * v_stride, cw);
    const uint32_t surface_row = l.chroma_row + row;
    for (uint32_t x = 0; x < cw; ++x) {
      tiled[gen7_y_tile_offset(l.pitch, 2u * x, surface_row, swizzle)] = ul[x];
      tiled[gen7_y_tile_offset(l.pitch, 2u * x + 1u, surface_row, swizzle)] = vl[x];
    }
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------------- the engine

IntelGen7VideoEngine::IntelGen7VideoEngine(allocators::IAllocator& allocator, IntelGen7Device& device, bool swizzle)
    : allocator_(allocator), device_(device), variant_(device.variant()), form_(mfx_form(device.variant())), swizzle_(swizzle) {}

bool IntelGen7VideoEngine::fail(Gen7VideoFailure failure, MemStatus status) {
  failure_ = failure;
  failure_status_ = status;
  return false;
}

bool IntelGen7VideoEngine::initialize() {
  failure_ = Gen7VideoFailure::None;
  failure_status_ = MemStatus::Ok;
  if (ready_) return true;
  if (!device_.running()) [[unlikely]] return fail(Gen7VideoFailure::NotReady);
  MemStatus s = scratch_.initialize(variant_, allocator_);
  if (s != MemStatus::Ok) [[unlikely]] return fail(Gen7VideoFailure::OutOfMemory, s);
  slots_.emplace(device_.ggtt());
  ppgtt_ = UniquePointer<IntelGen7Ppgtt>::make(allocator_, variant_, allocator_, slots_.value(), scratch_);
  addresses_ = UniquePointer<RangeAllocator<1024>>::make(allocator_);
  if (!ppgtt_ || !addresses_) [[unlikely]] {
    release_all();
    return fail(Gen7VideoFailure::OutOfMemory);
  }
  s = ppgtt_->initialize();
  if (s != MemStatus::Ok) [[unlikely]] {
    release_all();
    return fail(s == MemStatus::OutOfMemory ? Gen7VideoFailure::OutOfMemory : Gen7VideoFailure::NotReady, s);
  }
  if (!addresses_->reset(kVideoSpaceStart, IntelGen7Ppgtt::kSpace - kVideoSpaceStart)) [[unlikely]] {
    release_all();
    return fail(Gen7VideoFailure::OutOfMemory);
  }
  ready_ = true;
  return true;
}

void IntelGen7VideoEngine::release_all() {
  for (Gen7VideoRenderContext*& c : render_contexts_) {
    if (c == nullptr) continue;
    if (c->image.handle != 0 || c->image.ggtt != 0) device_.release_object(c->image);
    if (c->setup.handle != 0 || c->setup.ggtt != 0) device_.release_object(c->setup);
    *c = Gen7VideoRenderContext{};
    c = nullptr;
  }
  if (ppgtt_) ppgtt_->shutdown();
  ppgtt_ = UniquePointer<IntelGen7Ppgtt>();
  addresses_ = UniquePointer<RangeAllocator<1024>>();
  slots_.reset();
  scratch_.release();
  ready_ = false;
}

void IntelGen7VideoEngine::shutdown() {
  kernel::ScopedMutex run(run_lock_);
  kernel::ScopedMutex lock(space_lock_);
  if (!ready_ && !ppgtt_ && !scratch_.ready()) return;
  release_all();
}

void IntelGen7VideoEngine::suspend() {
  kernel::ScopedMutex run(run_lock_);   // a picture in progress finishes first
  __atomic_store_n(&suspended_, true, __ATOMIC_RELEASE);
}

void IntelGen7VideoEngine::resume() {
  kernel::ScopedMutex run(run_lock_);
  __atomic_store_n(&suspended_, false, __ATOMIC_RELEASE);
}

bool IntelGen7VideoEngine::allocate(Gen7VideoBuffer& buffer, uint64_t bytes, Gen7VideoFailure* failure) {
  Gen7VideoFailure ignored = Gen7VideoFailure::None;
  Gen7VideoFailure& f = failure != nullptr ? *failure : ignored;
  release(buffer);
  const uint64_t rounded = page_round(bytes);
  if (rounded == 0 || rounded > kVideoMaxBufferBytes) [[unlikely]] {
    f = Gen7VideoFailure::TooLarge;
    return false;
  }
  kernel::ScopedMutex lock(space_lock_);
  if (!ready_) [[unlikely]] {
    f = Gen7VideoFailure::NotReady;
    return false;
  }
  if (!buffer.memory.allocate(allocator_, rounded, kPage)) [[unlikely]] {
    f = Gen7VideoFailure::OutOfMemory;
    return false;
  }
  const Optional<uint64_t> at = addresses_->allocate(rounded, kPage);
  if (!at.has_value()) [[unlikely]] {
    buffer.memory.release();
    f = Gen7VideoFailure::TooLarge;
    return false;
  }
  const MemStatus s = ppgtt_->map(at.value(), buffer.memory.bus(), rounded, Gen7Mapping{Gen7Usage::Shared, false});
  if (s != MemStatus::Ok) [[unlikely]] {
    (void)addresses_->release(at.value());
    buffer.memory.release();
    f = s == MemStatus::OutOfMemory ? Gen7VideoFailure::OutOfMemory : Gen7VideoFailure::TooLarge;
    return false;
  }
  buffer.address = static_cast<uint32_t>(at.value());
  buffer.mapped = rounded;
  return true;
}

void IntelGen7VideoEngine::release(Gen7VideoBuffer& buffer) {
  if (buffer.mapped != 0) {
    kernel::ScopedMutex lock(space_lock_);
    if (ppgtt_) {
      (void)ppgtt_->unmap(buffer.address, buffer.mapped);   // (only fails for a range that was never mapped)
      (void)addresses_->release(buffer.address);
    }
  }
  buffer.memory.release();
  buffer.address = 0;
  buffer.mapped = 0;
}

bool IntelGen7VideoEngine::ensure(Gen7VideoBuffer& buffer, uint64_t bytes, Gen7VideoFailure* failure) {
  if (buffer.valid() && buffer.mapped >= bytes) return true;
  return allocate(buffer, bytes, failure);
}

Gen7VideoFailure IntelGen7VideoEngine::run(const Gen7VideoBuffer& batch, Gen7ContextHangState& hang) {
  kernel::ScopedMutex run(run_lock_);
  if (!usable() || !batch.valid()) [[unlikely]] return Gen7VideoFailure::NotReady;
  batch.memory.clean();
  const Gen7Batch batches[1] = {{batch.address, intel_mem::BatchMode::User}};
  Gen7Submit request;
  request.engine = Engine::Video;
  request.batches = ArrayView<const Gen7Batch>(batches);
  request.space = ppgtt_.get();
  request.hang = &hang;
  request.report_batch = 0;
  uint64_t fence = 0;
  __atomic_add_fetch(&jobs_, uint64_t{1}, __ATOMIC_ACQ_REL);
  const MemStatus s = device_.submit(request, &fence);
  if (s != MemStatus::Ok) [[unlikely]] {
    __atomic_add_fetch(&failed_jobs_, uint64_t{1}, __ATOMIC_ACQ_REL);
    return Gen7VideoFailure::SubmitRefused;
  }
  if (device_.wait(Engine::Video, fence, kVideoWaitUs) != driver::FenceStatus::Done) [[unlikely]] {
    __atomic_add_fetch(&failed_jobs_, uint64_t{1}, __ATOMIC_ACQ_REL);
    return Gen7VideoFailure::JobFailed;
  }
  return Gen7VideoFailure::None;
}

bool IntelGen7VideoEngine::create_render_context(Gen7VideoRenderContext& context, Gen7VideoFailure* failure) {
  // (Under space_lock_ from the check on: the objects are released here, not through release_render_context().)
  const auto refuse = [&](Gen7VideoFailure f) {
    if (context.image.handle != 0 || context.image.ggtt != 0) device_.release_object(context.image);
    if (context.setup.handle != 0 || context.setup.ggtt != 0) device_.release_object(context.setup);
    context = Gen7VideoRenderContext{};
    if (failure != nullptr) *failure = f;
    return false;
  };
  if (context.valid()) [[unlikely]] return refuse(Gen7VideoFailure::Refused);
  kernel::ScopedMutex lock(space_lock_);
  if (!ready_) [[unlikely]] return refuse(Gen7VideoFailure::NotReady);
  IntelGen7DefaultContext* golden = device_.default_context();
  if (golden == nullptr) [[unlikely]] return refuse(Gen7VideoFailure::NotReady);
  Gen7VideoRenderContext** slot = nullptr;
  for (Gen7VideoRenderContext*& c : render_contexts_)
    if (c == nullptr && slot == nullptr) slot = &c;
  if (slot == nullptr) [[unlikely]] return refuse(Gen7VideoFailure::Refused);
  // The image, started as the golden image.
  MemStatus s = device_.allocate_object(golden->image_bytes(), Gen7Usage::ContextImage, &context.image);
  if (s == MemStatus::Ok) {
    s = golden->fill_new_image(context.image.cpu.first(golden->image_bytes()));
    driver::dma_clean(context.image.cpu);
  }
  if (s != MemStatus::Ok) [[unlikely]] return refuse(Gen7VideoFailure::OutOfMemory);
  // The start-up batch: the L3 split for media (the URB and the data cluster the media block messages go through), GPGPU selected.
  L3Needs needs;
  needs.urb = true;
  needs.data_cluster = true;
  uint32_t l3 = 0;
  if (choose_l3_config(variant_, default_l3_weights(variant_, needs), &l3) != MemStatus::Ok) [[unlikely]] return refuse(Gen7VideoFailure::Refused);
  s = device_.allocate_object(kRenderSetupBytes, Gen7Usage::Shared, &context.setup);
  if (s != MemStatus::Ok) [[unlikely]] return refuse(Gen7VideoFailure::OutOfMemory);
  ArrayView<uint32_t> words;
  if (!context.setup.cpu.first(kRenderSetupBytes).try_cast<uint32_t>(&words)) [[unlikely]] return refuse(Gen7VideoFailure::Refused);
  context.tlb_scratch_ggtt = device_.scratch_ggtt() + 128u;
  IntelGen7StateEmitter emitter(variant_, context.tlb_scratch_ggtt, ScratchTarget{device_.scratch_ggtt() + 256u, true});
  intel_mem::IntelMemCommandWriter w{words};
  StartupOptions options;
  options.compute_only = true;
  options.l3_config = l3;
  s = emitter.context_startup(w, options);
  if (s == MemStatus::Ok && (!w.emit(mi::kBatchBufferEnd) || !w.pad_to(2))) [[unlikely]] s = MemStatus::NoSpace;
  if (s != MemStatus::Ok) [[unlikely]] return refuse(Gen7VideoFailure::Refused);
  driver::dma_clean(context.setup.cpu);
  context.image_valid = false;
  context.l3_generation = 0;
  *slot = &context;
  return true;
}

void IntelGen7VideoEngine::release_render_context(Gen7VideoRenderContext& context) {
  kernel::ScopedMutex lock(space_lock_);
  // A context shutdown() already released is no longer listed (and holds nothing).
  for (Gen7VideoRenderContext*& c : render_contexts_) {
    if (c != &context) continue;
    if (context.image.handle != 0 || context.image.ggtt != 0) device_.release_object(context.image);
    if (context.setup.handle != 0 || context.setup.ggtt != 0) device_.release_object(context.setup);
    c = nullptr;
  }
  context = Gen7VideoRenderContext{};
}

Gen7VideoFailure IntelGen7VideoEngine::run_render(const Gen7VideoBuffer& batch, Gen7VideoRenderContext& context, Gen7ContextHangState& hang) {
  kernel::ScopedMutex run(run_lock_);
  if (!usable() || !batch.valid() || !context.valid()) [[unlikely]] return Gen7VideoFailure::NotReady;
  batch.memory.clean();
  const Gen7Batch batches[2] = {{context.setup.ggtt, intel_mem::BatchMode::Privileged}, {batch.address, intel_mem::BatchMode::User}};
  Gen7Submit request;
  request.engine = Engine::Render;
  request.batches = ArrayView<const Gen7Batch>(batches);
  request.space = ppgtt_.get();
  request.context_image = context.image.ggtt;
  request.context_image_valid = context.image_valid;
  request.l3_generation = &context.l3_generation;
  request.hang = &hang;
  uint64_t fence = 0;
  __atomic_add_fetch(&jobs_, uint64_t{1}, __ATOMIC_ACQ_REL);
  const MemStatus s = device_.submit(request, &fence);
  if (s != MemStatus::Ok) [[unlikely]] {
    __atomic_add_fetch(&failed_jobs_, uint64_t{1}, __ATOMIC_ACQ_REL);
    return Gen7VideoFailure::SubmitRefused;
  }
  // The engine saves the context into the image at the next switch: from now on it is valid.
  context.image_valid = true;
  if (device_.wait(Engine::Render, fence, kVideoWaitUs) != driver::FenceStatus::Done) [[unlikely]] {
    context.image_valid = false;   // a reset does not save it
    __atomic_add_fetch(&failed_jobs_, uint64_t{1}, __ATOMIC_ACQ_REL);
    return Gen7VideoFailure::JobFailed;
  }
  return Gen7VideoFailure::None;
}

}  // namespace hardware::intel_gen7
