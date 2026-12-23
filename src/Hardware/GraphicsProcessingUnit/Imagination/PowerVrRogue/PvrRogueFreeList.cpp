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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFreeList.hpp"

namespace hardware::pvr_rogue {
namespace {

using Fl = fwif::RogueFwifFreelist;
using Hwrt = fwif::RogueFwifHwrtdata;
constexpr uint64_t kPhysicalPageLimit = uint64_t{1} << 44;   // an entry holds the page's physical address >> 12 in 32 bits

GpuStatus cleanup_status(FwStatus status, uint32_t word, bool* busy) {
  *busy = false;
  switch (status) {
    case FwStatus::Ok: break;
    case FwStatus::Busy:
    case FwStatus::NotRunning: *busy = true; return GpuStatus::Busy;
    case FwStatus::TimedOut: return GpuStatus::TimedOut;
    case FwStatus::BadSlot:
    case FwStatus::NotCreated: return GpuStatus::Invalid;
  }
  if ((word & kccb::kRtnCleanupBusy) != 0) {
    *busy = true;
    return GpuStatus::Busy;
  }
  return GpuStatus::Ok;
}

}  // namespace

uint32_t free_list_min_pages(const PvrRogueDeviceInfo& info) {
  if (info.has(Feature::Roguexe)) return info.has(Quirk::Brn66011) ? 40 : 25;
  return 50;
}

FwCommand make_freelist_grow_update(uint32_t freelist_fw_address, uint32_t delta_pages, uint32_t new_pages, uint32_t ready_pages) {
  FwCommand command(kccb::kFreelistGrowUpdate);
  const uint32_t base = fwif::RogueFwifKccbCmd::cmd_data_free_list_gs_data.offset;
  command.set32(base + fwif::RogueFwifFreelistGsData::freelist_fw_addr.offset, freelist_fw_address);
  command.set32(base + fwif::RogueFwifFreelistGsData::delta_pages.offset, delta_pages);
  command.set32(base + fwif::RogueFwifFreelistGsData::new_pages.offset, new_pages);
  command.set32(base + fwif::RogueFwifFreelistGsData::ready_pages.offset, ready_pages);
  return command;
}

FwCommand make_freelists_reconstruction_update(ArrayView<const uint32_t> ids) {
  FwCommand command(kccb::kFreelistsReconstructionUpdate);
  const uint32_t base = fwif::RogueFwifKccbCmd::cmd_data_free_lists_reconstruction_data.offset;
  const uint32_t count = ids.size() < kReconstructionMaxIds ? static_cast<uint32_t>(ids.size()) : kReconstructionMaxIds;
  command.set32(base + fwif::RogueFwifFreelistsReconstructionData::freelist_count.offset, count);
  for (uint32_t i = 0; i < count; ++i) command.set32(base + fwif::RogueFwifFreelistsReconstructionData::freelist_ids.offset + 4 * i, ids[i]);
  return command;
}

GpuStatus PvrRogueFreeList::create(PvrRogueFirmwareHeap& heap, PvrRogueVmContext& vm, const FreeListArgs& args) {
  if (object_.valid()) [[unlikely]] return GpuStatus::Invalid;
  // Section 10, validation.
  const uint32_t initial = args.initial_pages, max = args.max_pages, grow = args.grow_pages;
  if (args.grow_threshold > 100 || initial > max || grow > max || max == 0 || max > kFreeListMaxPages) [[unlikely]] return GpuStatus::Invalid;
  if ((initial < max && grow == 0) || (initial == max && grow != 0)) [[unlikely]] return GpuStatus::Invalid;
  if (((initial | max | grow) & 3) != 0) [[unlikely]] return GpuStatus::Invalid;   // the list base is 16-byte aligned
  SharedPointer<PvrRogueBuffer> list;
  uint64_t offset = 0;
  if (!vm.find(args.gpu_address, uint64_t{max} * kFreeListEntryBytes, &list, &offset)) [[unlikely]] return GpuStatus::Invalid;
  if ((list->flags() & kBoAllowCpuUserspaceAccess) != 0 || (list->flags() & kBoPmFwProtect) == 0) [[unlikely]] return GpuStatus::Invalid;

  kernel::ScopedMutex hold(mutex_);
  const FwMemoryError error = heap.allocate(Fl::kSize, false, object_);
  if (error != FwMemoryError::None) [[unlikely]] return error == FwMemoryError::NotReady ? GpuStatus::Invalid : GpuStatus::NoMemory;
  list_ = static_cast<SharedPointer<PvrRogueBuffer>&&>(list);
  list_offset_ = offset;
  gpu_address_ = args.gpu_address;
  max_ = max;
  grow_ = grow;
  threshold_ = args.grow_threshold;
  id_ = args.id;
  current_ = ready_ = 0;
  below_4g_ = heap.phys_bus_width() <= 32;
  // The initial pages through the grow routine, then the ready pages held back.
  if (initial != 0 && !grow_locked(initial)) [[unlikely]] {
    blocks_.clear();
    object_.release();
    list_.reset();
    return GpuStatus::NoMemory;
  }
  ready_ = free_list_ready_pages(current_, threshold_, grow_);
  current_ -= ready_;
  write_object_locked();
  return GpuStatus::Ok;
}

void PvrRogueFreeList::release() {
  kernel::ScopedMutex hold(mutex_);
  blocks_.clear();
  hwrt_.clear();
  object_.release();
  list_.reset();
  current_ = ready_ = max_ = 0;
}

uint32_t PvrRogueFreeList::current_pages() {
  kernel::ScopedMutex hold(mutex_);
  return current_;
}
uint32_t PvrRogueFreeList::ready_pages() {
  kernel::ScopedMutex hold(mutex_);
  return ready_;
}
uint32_t PvrRogueFreeList::block_count() {
  kernel::ScopedMutex hold(mutex_);
  return static_cast<uint32_t>(blocks_.count());
}

bool PvrRogueFreeList::insert_locked(const Block& block) {
  // Section 10: the block's first entry is at max - current - num, rounded down to a 16-byte boundary in bytes.
  if (block.pages > max_ - current_) [[unlikely]] return false;
  uint64_t index = ((uint64_t{max_ - current_ - block.pages} * kFreeListEntryBytes) & ~uint64_t{15}) / kFreeListEntryBytes;
  for (const driver::DmaBuffer& chunk : block.chunks) {
    for (uint64_t page = 0; page < chunk.size(); page += kFreeListPageBytes) {
      const uint64_t physical = chunk.bus() + page;
      if (!list_->write32(list_offset_ + index * kFreeListEntryBytes, static_cast<uint32_t>(physical >> 12))) [[unlikely]] return false;
      ++index;
    }
  }
  current_ += block.pages;
  return true;
}

bool PvrRogueFreeList::grow_locked(uint32_t pages) {
  if (pages == 0 || pages > max_ - current_ - ready_ || current_ + ready_ > max_) [[unlikely]] return false;   // never past max_pages
  UniquePointer<Block> block = UniquePointer<Block>::make(allocator_, allocator_);
  if (!block || !blocks_.reserve(blocks_.count() + 1)) [[unlikely]] return false;
  block->pages = pages;
  const driver::DmaZone zone = below_4g_ ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere;
  for (uint32_t done = 0; done < pages; done += kChunkPages) {
    const uint32_t count = pages - done < kChunkPages ? pages - done : kChunkPages;
    driver::DmaBuffer chunk;
    if (!chunk.allocate(allocator_, uint64_t{count} * kFreeListPageBytes, kFreeListPageBytes, zone)) [[unlikely]] return false;
    if (chunk.bus() >= kPhysicalPageLimit || chunk.size() > kPhysicalPageLimit - chunk.bus()) [[unlikely]] return false;
    // The pages are the parameter manager's (cached host memory): nothing of the CPU's may be left in the caches over them.
    chunk.clean();
    if (!block->chunks.push_back(static_cast<driver::DmaBuffer&&>(chunk))) [[unlikely]] return false;
  }
  if (!insert_locked(*block)) [[unlikely]] return false;
  return blocks_.push_back(static_cast<UniquePointer<Block>&&>(block));   // (reserved above)
}

void PvrRogueFreeList::write_object_locked() {
  if (!object_.valid()) return;
  object_.zero();
  object_.write(Fl::freelist_dev_addr, gpu_address_);
  object_.write(Fl::current_dev_addr, (gpu_address_ + uint64_t{max_ - current_} * kFreeListEntryBytes) & ~uint64_t{15});
  object_.write(Fl::current_stack_top, current_ - 1);
  object_.write(Fl::max_pages, max_);
  object_.write(Fl::grow_pages, grow_);
  object_.write(Fl::current_pages, current_);
  object_.write(Fl::ready_pages, ready_);
  object_.write(Fl::freelist_id, id_);
  object_.write(Fl::grow_pending, 0);
}

void PvrRogueFreeList::write_object() {
  kernel::ScopedMutex hold(mutex_);
  write_object_locked();
}

FwCommand PvrRogueFreeList::grow_request() {
  kernel::ScopedMutex hold(mutex_);
  // The firmware has used the ready pages when it asks.
  current_ += ready_;
  ready_ = 0;
  const uint32_t delta = grow_locked(grow_) ? grow_ : 0;
  ready_ = free_list_ready_pages(current_, threshold_, grow_);
  current_ -= ready_;
  return make_freelist_grow_update(object_.fw_address(), delta, current_ + ready_, ready_);
}

void PvrRogueFreeList::reconstruct() {
  kernel::ScopedMutex hold(mutex_);
  if (!object_.valid()) return;
  current_ = 0;
  for (const UniquePointer<Block>& block : blocks_) (void)insert_locked(*block);   // (the blocks fitted before: they fit again)
  current_ = ready_ < current_ ? current_ - ready_ : 0;
  const uint32_t fw_current = static_cast<uint32_t>(object_.read(Fl::current_pages));
  object_.write(Fl::current_stack_top, fw_current - 1);
  object_.write(Fl::allocated_page_count, 0);
  object_.write(Fl::allocated_mmu_page_count, 0);
  for (const PvrRogueFwObject* hwrt : hwrt_) {
    hwrt->write(Hwrt::state, kRtDataStateHwr);
    hwrt->write(Hwrt::hwrt_data_flags, hwrt->read(Hwrt::hwrt_data_flags) & ~uint64_t{kHwrtDataHasLastGeom});
  }
}

GpuStatus PvrRogueFreeList::cleanup(PvrRogueFwRuntime& runtime, IFwccbHandler& drain) {
  if (!object_.valid()) return GpuStatus::Ok;
  uint32_t word = 0;
  bool busy = false;
  FwStatus sent = runtime.send_and_wait(make_cleanup_command(CleanupType::Freelist, object_.fw_address()), kCommandTimeoutUs, &word);
  const GpuStatus status = cleanup_status(sent, word, &busy);
  if (!busy) return status;
  // A grow request for this list may be outstanding: answer every pending FWCCB command, then try once more.
  (void)runtime.drain_fwccb(drain);
  word = 0;
  sent = runtime.send_and_wait(make_cleanup_command(CleanupType::Freelist, object_.fw_address()), kCommandTimeoutUs, &word);
  return cleanup_status(sent, word, &busy);
}

bool PvrRogueFreeList::add_hwrt(const PvrRogueFwObject* hwrt_data) {
  kernel::ScopedMutex hold(mutex_);
  return hwrt_.push_back(hwrt_data);
}

void PvrRogueFreeList::remove_hwrt(const PvrRogueFwObject* hwrt_data) {
  kernel::ScopedMutex hold(mutex_);
  for (uint64_t i = 0; i < hwrt_.count(); ++i) {
    if (hwrt_[i] == hwrt_data) {
      (void)hwrt_.remove_at(i);
      return;
    }
  }
}

}  // namespace hardware::pvr_rogue
