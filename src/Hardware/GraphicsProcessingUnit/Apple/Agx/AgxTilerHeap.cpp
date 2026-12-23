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

#include "AgxTilerHeap.hpp"
#include "AgxJob.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::agx {

namespace {
namespace B = fw::buffer;

constexpr uint64_t align_up(uint64_t x, uint64_t n) { return (x + n - 1) / n * n; }

// A u32 of a list the firmware reads (page and block lists): little-endian at index `i`.
void put32(ByteView list, uint64_t i, uint32_t value) {
  ByteWriter w(list.subview(i * 4, 4));
  w.le32(value);
}
}  // namespace

// --- AgxBufferManager

AgxBufferManager::AgxBufferManager() {
  for (uint32_t slot = 0; slot < tvb::kSlots; ++slot) free_order_[slot] = static_cast<uint8_t>(slot);
  free_count_ = tvb::kSlots;
}

Status AgxBufferManager::acquire_locked(AgxTilerHeap* heap, uint32_t preferred, uint32_t* slot) {
  *slot = tvb::kNoSlot;
  if (free_count_ == 0) return Status::Busy;   // all held by heaps with renders in flight: the caller waits
  uint32_t position = 0;                        // the least recently released
  if (preferred < tvb::kSlots && owners_[preferred] == nullptr) {
    for (uint32_t i = 0; i < free_count_; ++i) {
      if (free_order_[i] == preferred) {
        position = i;
        break;
      }
    }
  }
  const uint32_t taken = free_order_[position];
  for (uint32_t i = position; i + 1 < free_count_; ++i) free_order_[i] = free_order_[i + 1];
  --free_count_;
  owners_[taken] = heap;
  *slot = taken;
  return Status::Ok;
}

void AgxBufferManager::release_locked(uint32_t slot) {
  if (slot >= tvb::kSlots || owners_[slot] == nullptr) [[unlikely]] return;
  owners_[slot] = nullptr;
  free_order_[free_count_++] = static_cast<uint8_t>(slot);
}

Status AgxBufferManager::grow(uint32_t slot) {
  if (slot >= tvb::kSlots) [[unlikely]] return Status::Invalid;
  kernel::ScopedMutex guard(lock_);
  AgxTilerHeap* heap = owners_[slot];
  if (heap == nullptr) [[unlikely]] return Status::NotFound;   // the slot was released (a late event)
  return heap->sync_grow();                                    // under the lock: the heap cannot be destroyed meanwhile
}

AgxTilerHeap* AgxBufferManager::owner(uint32_t slot) {
  if (slot >= tvb::kSlots) [[unlikely]] return nullptr;
  kernel::ScopedMutex guard(lock_);
  return owners_[slot];
}

uint32_t AgxBufferManager::free_count() {
  kernel::ScopedMutex guard(lock_);
  return free_count_;
}

// --- AgxTilerHeap

Status AgxTilerHeap::create(const AgxTilerHeapConfig& config) {
  if (created() || config.chip == nullptr || config.clusters == 0 || config.initial_blocks > tvb::kMaxBlocks) [[unlikely]] return Status::Invalid;
  const fw::Combination c = combination_;
  chip_ = config.chip;
  clusters_ = config.clusters;
  const uint64_t factor = clusters_ > 1 ? clusters_ + 1 : 1;
  preempt_sizes_[0] = uint64_t{chip_->preempt1_size} * factor;
  preempt_sizes_[1] = uint64_t{chip_->preempt2_size} * factor;
  preempt_sizes_[2] = uint64_t{chip_->preempt3_size} * factor;
  Status status = space_.allocate(AgxKernelHeap::Private, B::Info::kLayout.bytes(c), AgxHeap::kGranule, &info_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::Shared, B::BlockControl::kLayout.bytes(c), AgxHeap::kGranule, &block_control_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::Shared, B::Counter::kLayout.bytes(c), AgxHeap::kGranule, &counter_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::Shared, B::Stats::kLayout.bytes(c), AgxHeap::kGranule, &stats_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::Shared, tvb::kKernelBufferBytes, AgxHeap::kGranule, &kernel_buffer_);
  if (status == Status::Ok) status = vm_.allocate(AgxVmHeap::FirmwarePrivate, uint64_t{4} * tvb::kMaxPages, AgxHeap::kGranule, &page_list_);
  if (status == Status::Ok) status = vm_.allocate(AgxVmHeap::FirmwarePrivate, uint64_t{8} * tvb::kMaxBlocks, AgxHeap::kGranule, &block_list_);
  if (status == Status::Ok && !blocks_.reserve(tvb::kMaxBlocks)) [[unlikely]] status = Status::OutOfMemory;
  if (status != Status::Ok) [[unlikely]] {
    kernel::ScopedMutex guard(lock_);
    free_all_locked();
    return status;
  }
  // Info (13.1).
  AgxFwView info(info_.cpu, B::Info::kLayout, c);
  info.set_signed(B::Info::cur_id, -1);
  info.set(B::Info::page_list, page_list_.gpu);
  info.set(B::Info::page_list_size, uint64_t{4} * tvb::kMaxPages);
  info.set(B::Info::max_blocks, tvb::kMaxBlocks);
  info.set(B::Info::block_list, block_list_.gpu);
  info.set(B::Info::block_ctl, block_control_.gpu);
  info.set(B::Info::block_size, tvb::kBlockBytes);
  info.set(B::Info::counter, counter_.gpu);
  info.set(B::Info::unk_80, tvb::kInfoUnk80);
  info.set(B::Info::max_pages, tvb::kMaxPages);
  info.set(B::Info::max_pages_nomemless, tvb::kMaxPagesNomemless);
  AgxFwView stats(stats_.cpu, B::Stats::kLayout, c);
  stats.store32(B::Stats::reset, 1);
  if (!info.ok() || !stats.ok()) [[unlikely]] {
    kernel::ScopedMutex guard(lock_);
    free_all_locked();
    return Status::Invalid;
  }
  kernel::ScopedMutex guard(lock_);
  status = grow_locked(config.initial_blocks);
  if (status != Status::Ok) [[unlikely]] {
    free_all_locked();
    return status;
  }
  return Status::Ok;
}

void AgxTilerHeap::free_all_locked() {
  for (uint64_t i = 0; i < blocks_.count(); ++i) (void)vm_.free(AgxVmHeap::GpuShared, blocks_[i]);
  (void)blocks_.resize(0);
  if (tpc_.valid()) (void)vm_.free(AgxVmHeap::FirmwarePrivate, tpc_.gpu);
  for (uint64_t i = 0; i < retired_tpcs_.count(); ++i) (void)vm_.free(AgxVmHeap::FirmwarePrivate, retired_tpcs_[i].gpu);
  (void)retired_tpcs_.resize(0);
  if (block_list_.valid()) (void)vm_.free(AgxVmHeap::FirmwarePrivate, block_list_.gpu);
  if (page_list_.valid()) (void)vm_.free(AgxVmHeap::FirmwarePrivate, page_list_.gpu);
  if (stats_.valid()) (void)space_.free(AgxKernelHeap::Shared, stats_.gpu);
  if (kernel_buffer_.valid()) (void)space_.free(AgxKernelHeap::Shared, kernel_buffer_.gpu);
  if (counter_.valid()) (void)space_.free(AgxKernelHeap::Shared, counter_.gpu);
  if (block_control_.valid()) (void)space_.free(AgxKernelHeap::Shared, block_control_.gpu);
  if (info_.valid()) (void)space_.free(AgxKernelHeap::Private, info_.gpu);
  info_ = block_control_ = counter_ = stats_ = kernel_buffer_ = page_list_ = block_list_ = tpc_ = AgxAllocation();
  bound_blocks_ = info_blocks_ = 0;
}

Status AgxTilerHeap::destroy() {
  {
    kernel::ScopedMutex slots(manager_.lock_);
    if (in_flight_ != 0) [[unlikely]] return Status::Busy;
  }
  kernel::ScopedMutex guard(lock_);
  free_all_locked();
  return Status::Ok;
}

void AgxTilerHeap::write_info_counts_locked() {
  const uint32_t blocks = static_cast<uint32_t>(blocks_.count());
  const uint32_t pages = blocks * tvb::kPagesPerBlock;
  AgxFwView info(info_.cpu, B::Info::kLayout, combination_);
  info.store32(B::Info::page_count, pages);
  info.store32(B::Info::block_count, blocks);
  info.store32(B::Info::last_page, pages != 0 ? pages - 1 : 0);
  info_blocks_ = blocks;
}

Status AgxTilerHeap::grow_locked(uint32_t target) {
  const uint32_t current = static_cast<uint32_t>(blocks_.count());
  if (target <= current) return Status::Ok;
  if (target > tvb::kMaxBlocks) [[unlikely]] return Status::OutOfMemory;   // ENOMEM: past the absolute limit (10.13)
  // Allocate every new block first, so that a failure adds none.
  for (uint32_t i = current; i < target; ++i) {
    AgxAllocation block;
    const Status status = vm_.allocate(AgxVmHeap::GpuShared, tvb::kBlockBytes, tvb::kPageBytes, &block);
    if (status != Status::Ok || (block.gpu & (tvb::kPageBytes - 1)) != 0) [[unlikely]] {
      if (status == Status::Ok) (void)vm_.free(AgxVmHeap::GpuShared, block.gpu);
      while (blocks_.count() > current) {
        (void)vm_.free(AgxVmHeap::GpuShared, blocks_[blocks_.count() - 1]);
        (void)blocks_.resize(blocks_.count() - 1);
      }
      return status == Status::Ok ? Status::Invalid : status;
    }
    (void)blocks_.push_back(block.gpu);   // room reserved at create()
  }
  // Then publish them: block list entry 2 x block, the four page numbers, BlockControl.
  for (uint32_t i = current; i < target; ++i) {
    const uint32_t page = static_cast<uint32_t>(blocks_[i] >> tvb::kPageShift);
    put32(block_list_.cpu, uint64_t{2} * i, page);
    for (uint32_t j = 0; j < tvb::kPagesPerBlock; ++j) put32(page_list_.cpu, uint64_t{i} * tvb::kPagesPerBlock + j, page + j);
  }
  __atomic_thread_fence(__ATOMIC_RELEASE);
  AgxFwView control(block_control_.cpu, B::BlockControl::kLayout, combination_);
  control.store32(B::BlockControl::total, target);
  control.store32(B::BlockControl::wptr, target);
  // Info only while no render is in flight: then the firmware does not use it (read without the manager's lock, see prepare_render()).
  if (__atomic_load_n(&in_flight_, __ATOMIC_ACQUIRE) == 0) write_info_counts_locked();
  return Status::Ok;
}

Status AgxTilerHeap::ensure_blocks(uint32_t blocks, bool* grew) {
  if (grew != nullptr) *grew = false;
  if (!created()) [[unlikely]] return Status::Invalid;
  kernel::ScopedMutex guard(lock_);
  const uint32_t before = static_cast<uint32_t>(blocks_.count());
  const Status status = grow_locked(blocks);
  if (grew != nullptr) *grew = blocks_.count() != before;
  return status;
}

Status AgxTilerHeap::sync_grow() {
  if (!created()) [[unlikely]] return Status::Invalid;
  kernel::ScopedMutex guard(lock_);
  return grow_locked(static_cast<uint32_t>(blocks_.count()) + tvb::kGrowTvbBlocks);
}

Status AgxTilerHeap::prepare_render(uint32_t min_blocks, AgxRenderBinding* out) {
  *out = AgxRenderBinding();
  if (!created()) [[unlikely]] return Status::Invalid;
  {
    // Growth from the statistics (the most pages used since the last reset), then to the render's minimum.
    kernel::ScopedMutex guard(lock_);
    AgxFwView stats(stats_.cpu, B::Stats::kLayout, combination_);
    const uint32_t used = stats.load32(B::Stats::max_pages);
    stats.store32(B::Stats::reset, 1);
    // (64-bit: the firmware writes `used`.)
    const uint64_t need = (uint64_t{2} * used + tvb::kPagesPerBlock - 1) / tvb::kPagesPerBlock;
    const uint64_t want = (uint64_t{3} * used + tvb::kPagesPerBlock - 1) / tvb::kPagesPerBlock;
    const uint32_t need_blocks = static_cast<uint32_t>(need < tvb::kMaxBlocksNomemless ? need : tvb::kMaxBlocksNomemless);
    const uint32_t want_blocks = static_cast<uint32_t>(want < tvb::kMaxBlocksNomemless ? want : tvb::kMaxBlocksNomemless);
    if (need_blocks > blocks_.count()) {
      const Status grown = grow_locked(want_blocks);
      if (grown != Status::Ok) [[unlikely]] return grown;
    }
    const Status grown = grow_locked(min_blocks);
    if (grown != Status::Ok) [[unlikely]] return grown;
  }
  uint32_t slot = tvb::kNoSlot;
  bool changed = false, first = false;
  {
    kernel::ScopedMutex slots(manager_.lock_);
    if (in_flight_ == 0) {
      const Status acquired = manager_.acquire_locked(this, previous_slot_, &slot);
      if (acquired != Status::Ok) return acquired;   // Busy: wait for a render to finish
      changed = slot != previous_slot_;
      slot_ = slot;
      first = true;
    }
    slot = slot_;
    __atomic_store_n(&in_flight_, in_flight_ + 1, __ATOMIC_RELEASE);
  }
  kernel::ScopedMutex guard(lock_);
  const uint32_t blocks = static_cast<uint32_t>(blocks_.count());
  // A growth that raced with the last render's retirement left Info behind; nothing else uses the heap now, so bring it up to date.
  if (first && info_blocks_ != blocks) write_info_counts_locked();
  out->slot = slot;
  out->init_buffer = changed || bound_blocks_ != blocks;
  out->block_count = blocks;
  out->info_gpu = info_.gpu;
  bound_blocks_ = blocks;
  return Status::Ok;
}

void AgxTilerHeap::render_queued() {
  kernel::ScopedMutex guard(lock_);
  if (!counter_.valid()) [[unlikely]] return;
  AgxFwView counter(counter_.cpu, B::Counter::kLayout, combination_);
  counter.store32(B::Counter::count, counter.load32(B::Counter::count) + 1);   // a load and a store, as the reference driver does
}

void AgxTilerHeap::render_retired() {
  bool idle = false;
  {
    kernel::ScopedMutex slots(manager_.lock_);
    if (in_flight_ == 0) [[unlikely]] return;
    __atomic_store_n(&in_flight_, in_flight_ - 1, __ATOMIC_RELEASE);
    if (in_flight_ == 0) {
      manager_.release_locked(slot_);
      previous_slot_ = slot_;
      slot_ = tvb::kNoSlot;
      idle = true;
    }
  }
  if (idle) free_retired_tpcs();
}

void AgxTilerHeap::free_retired_tpcs() {
  kernel::ScopedMutex guard(lock_);
  for (uint64_t i = 0; i < retired_tpcs_.count(); ++i) (void)vm_.free(AgxVmHeap::FirmwarePrivate, retired_tpcs_[i].gpu);
  (void)retired_tpcs_.resize(0);
}

Status AgxTilerHeap::tpc(uint64_t bytes, uint64_t* gpu) {
  *gpu = 0;
  if (!created() || bytes == 0) [[unlikely]] return Status::Invalid;
  const uint64_t rounded = align_up(bytes, uat::kPageBytes);
  kernel::ScopedMutex guard(lock_);
  if (tpc_.valid() && tpc_.cpu.size() >= rounded) {
    *gpu = tpc_.gpu;
    return Status::Ok;
  }
  if (tpc_.valid() && !retired_tpcs_.reserve(retired_tpcs_.count() + 1)) [[unlikely]] return Status::OutOfMemory;
  AgxAllocation fresh;
  const Status status = vm_.allocate(AgxVmHeap::FirmwarePrivate, rounded, AgxHeap::kGranule, &fresh);
  if (status != Status::Ok) [[unlikely]] return status;
  if (tpc_.valid()) (void)retired_tpcs_.push_back(tpc_);   // renders in flight may still use it
  tpc_ = fresh;
  *gpu = tpc_.gpu;
  return Status::Ok;
}

uint32_t AgxTilerHeap::block_count() const {
  kernel::ScopedMutex guard(lock_);
  return static_cast<uint32_t>(blocks_.count());
}

uint64_t AgxTilerHeap::block_gpu(uint32_t block) const {
  kernel::ScopedMutex guard(lock_);
  return block < blocks_.count() ? blocks_[block] : 0;
}

uint32_t AgxTilerHeap::in_flight() const { return __atomic_load_n(&in_flight_, __ATOMIC_ACQUIRE); }

uint32_t AgxTilerHeap::slot() const {
  kernel::ScopedMutex slots(manager_.lock_);
  return slot_;
}

void agx_write_init_buffer(AgxFwView& command, uint32_t vm_slot, const AgxRenderBinding& binding, uint32_t stamp_value) {
  command.set(B::InitBuffer::tag, job::kTagInitBuffer);
  command.set(B::InitBuffer::vm_slot, vm_slot);
  command.set(B::InitBuffer::buffer_slot, binding.slot);
  command.set(B::InitBuffer::unk_c, 0);
  command.set(B::InitBuffer::block_count, binding.block_count);
  command.set(B::InitBuffer::buffer, binding.info_gpu);
  command.set(B::InitBuffer::stamp_value, stamp_value);
}

// --- AgxScene

void AgxScene::release() {
  const struct {
    AgxAllocation* allocation;
    AgxVmHeap heap;
  } vm_owned[] = {{&user_buffer_, AgxVmHeap::GpuShared}, {&heap_meta_, AgxVmHeap::GpuShared}, {&tilemap_, AgxVmHeap::GpuShared},
                  {&preempt_, AgxVmHeap::GpuShared},     {&cluster_tilemaps_, AgxVmHeap::GpuShared}, {&cluster_meta_, AgxVmHeap::GpuShared},
                  {&aux_fb_, AgxVmHeap::GpuShared}};
  for (const auto& owned : vm_owned) {
    if (owned.allocation->valid()) (void)vm_.free(owned.heap, owned.allocation->gpu);
    *owned.allocation = AgxAllocation();
  }
  if (control_word_.valid()) (void)space_.free(AgxKernelHeap::Gpu, control_word_.gpu);
  if (scene_.valid()) (void)space_.free(AgxKernelHeap::Shared, scene_.gpu);
  control_word_ = scene_ = AgxAllocation();
  preempt2_off_ = preempt3_off_ = 0;
  for (uint64_t& off : meta_off_) off = 0;
  tpc_gpu_ = tpc_size_ = 0;
}

Status AgxScene::create(AgxTilerHeap& heap, const AgxTileInfo& info) {
  if (created() || !heap.created() || heap.chip() == nullptr) [[unlikely]] return Status::Invalid;
  const ChipConfig& chip = *heap.chip();
  const bool clustered = heap.clusters() > 1;
  if (clustered && !chip.has_clustering) [[unlikely]] return Status::Invalid;
  const fw::Combination c = combination_;
  const bool g14x = c == fw::Combination::G14X_V13_5;
  const uint64_t p1 = heap.preempt_size(0), p2 = heap.preempt_size(1), p3 = heap.preempt_size(2);

  Status status = vm_.allocate(AgxVmHeap::GpuShared, clustered ? tvb::kUserBufferClusteredBytes : tvb::kUserBufferBytes, AgxHeap::kGranule, &user_buffer_);
  if (status == Status::Ok) status = vm_.allocate(AgxVmHeap::GpuShared, tvb::kHeapMetaBytes + info.layermeta_size, AgxHeap::kGranule, &heap_meta_);
  if (status == Status::Ok) status = vm_.allocate(AgxVmHeap::GpuShared, info.tilemap_size, AgxHeap::kGranule, &tilemap_);
  if (status == Status::Ok) status = vm_.allocate(AgxVmHeap::GpuShared, p1 + p2 + p3, AgxHeap::kGranule, &preempt_);
  if (status == Status::Ok) status = heap.tpc(info.tpc_size, &tpc_gpu_);
  if (status == Status::Ok && clustered) {
    const uint64_t layermeta = uint64_t{info.layermeta_size} * chip.max_splits;
    const uint64_t meta1 = align_up(uint64_t{info.meta1_blocks} * chip.meta1_blocksize, tvb::kMetaAlign);
    const uint64_t meta2 = align_up(chip.meta2_size, tvb::kMetaAlign), meta3 = align_up(chip.meta3_size, tvb::kMetaAlign);
    meta_off_[0] = layermeta;
    meta_off_[1] = layermeta + meta1;
    meta_off_[2] = layermeta + meta1 + meta2;
    meta_off_[3] = layermeta + meta1 + meta2 + meta3;
    status = vm_.allocate(AgxVmHeap::GpuShared, uint64_t{chip.max_splits} * info.tilemap_size, AgxHeap::kGranule, &cluster_tilemaps_);
    if (status == Status::Ok) status = vm_.allocate(AgxVmHeap::GpuShared, meta_off_[3] + chip.meta4_size, AgxHeap::kGranule, &cluster_meta_);
  }
  if (status == Status::Ok && g14x) status = space_.allocate(AgxKernelHeap::Gpu, 4, AgxHeap::kGranule, &control_word_);
  if (status == Status::Ok) status = vm_.allocate(AgxVmHeap::GpuShared, 0x8000, AgxHeap::kGranule, &aux_fb_);   // 10.14: the aux framebuffer
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::Shared, B::Scene::kLayout.bytes(c), AgxHeap::kGranule, &scene_);
  if (status != Status::Ok) [[unlikely]] {
    release();
    return status;
  }
  preempt2_off_ = p1;
  preempt3_off_ = p1 + p2;
  tpc_size_ = align_up(info.tpc_size, uat::kPageBytes);
  AgxFwView scene(scene_.cpu, B::Scene::kLayout, c);
  if (g14x) {
    scene.set(B::Scene::control_word, control_word_.gpu);
    scene.set(B::Scene::control_word2, control_word_.gpu);
  }
  scene.store32(B::Scene::pass_page_count, 0);
  scene.set(B::Scene::user_buffer, user_buffer_.gpu);
  scene.set(B::Scene::stats, heap.stats_gpu());
  if (!scene.ok()) [[unlikely]] {
    release();
    return Status::Invalid;
  }
  return Status::Ok;
}

}  // namespace hardware::agx
