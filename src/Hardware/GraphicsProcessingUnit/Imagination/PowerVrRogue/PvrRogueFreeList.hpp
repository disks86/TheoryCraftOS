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

// A free list of a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.md section 10, "Free lists"; section 17 CREATE_FREE_LIST): the parameter
// manager's pool of 4 KiB pages. The list itself is a user buffer object of u32 entries (page physical address >> 12) that must be PM_FW_PROTECT, not
// CPU-mappable and at least max * 4 bytes; the pages are host memory in blocks, written into the list from the top; the firmware object
// rogue_fwif_freelist describes it.
//
//   create        validation of section 10, the initial pages added through the grow routine, the ready pages held back, the firmware object.
//   grow          FWCCB FREELIST_GROW: current += ready, ready = 0; grow_pages more pages; ready recomputed and taken off current; the reply
//                 FREELIST_GROW_UPDATE (delta 0 when the pages could not be allocated).
//   reconstruct   FWCCB FREELISTS_RECONSTRUCTION: the list rewritten from every block, current reduced by the existing ready pages, the firmware
//                 object's stack top and allocation counts reset, every HWRT data that uses it as its local list set to state HWR without HAS_LAST_GEOM.
//   cleanup       CLEANUP (FREELIST); on CLEANUP_BUSY every pending FWCCB command is processed (a grow for this list may be waiting) and the cleanup
//                 sent once more.
//
// Locking: a mutex over the host state, the blocks and the HWRT list (grow and reconstruction come from the deferred work, creation and destruction
// from user threads). The firmware object is written under it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwRuntime.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVmContext.hpp"

namespace hardware::pvr_rogue {

inline constexpr uint32_t kFreeListPageBytes = 4096;
inline constexpr uint32_t kFreeListEntryBytes = 4;
inline constexpr uint32_t kFreeListMaxPages = static_cast<uint32_t>((uint64_t{2} << 30) / kFreeListPageBytes);
// rogue_fwif_rtdata_state HWR and the hwrt_data_flags bit HAS_LAST_GEOM (values from Linux pvr_rogue_fwif.h; see the status file).
inline constexpr uint32_t kRtDataStateHwr = 9;
inline constexpr uint32_t kHwrtDataHasLastGeom = 1u << 2;

// Section 10: 50 pages; 25 on ROGUEXE cores; 40 on ROGUEXE cores with BRN66011.
uint32_t free_list_min_pages(const PvrRogueDeviceInfo& info);
// min(n * grow_threshold / 100, grow_pages) & ~3.
constexpr uint32_t free_list_ready_pages(uint32_t pages, uint32_t grow_threshold, uint32_t grow_pages) {
  const uint64_t share = uint64_t{pages} * grow_threshold / 100;
  return static_cast<uint32_t>(share < grow_pages ? share : grow_pages) & ~3u;
}

struct FreeListArgs {
  uint64_t gpu_address = 0;
  uint32_t initial_pages = 0;
  uint32_t max_pages = 0;
  uint32_t grow_pages = 0;
  uint32_t grow_threshold = 0;
  uint32_t id = 0;   // freelist_id: host-chosen, unique per device
};

FwCommand make_freelist_grow_update(uint32_t freelist_fw_address, uint32_t delta_pages, uint32_t new_pages, uint32_t ready_pages);
// FREELISTS_RECONSTRUCTION_UPDATE with the IDs (at most 18).
FwCommand make_freelists_reconstruction_update(ArrayView<const uint32_t> ids);
inline constexpr uint32_t kReconstructionMaxIds = fwif::RogueFwifFreelistsReconstructionData::freelist_ids.bytes / 4;

class PvrRogueFreeList {
 public:
  explicit PvrRogueFreeList(allocators::IAllocator& allocator) : allocator_(allocator), blocks_(allocator), hwrt_(allocator) {}
  ~PvrRogueFreeList() { release(); }
  PvrRogueFreeList(const PvrRogueFreeList&) = delete;
  PvrRogueFreeList& operator=(const PvrRogueFreeList&) = delete;

  [[nodiscard]] GpuStatus create(PvrRogueFirmwareHeap& heap, PvrRogueVmContext& vm, const FreeListArgs& args);
  void release();
  bool ready() const { return object_.valid(); }

  uint32_t id() const { return id_; }
  uint32_t fw_address() const { return object_.fw_address(); }
  const PvrRogueFwObject& object() const { return object_; }
  uint32_t current_pages();
  uint32_t ready_pages();
  uint32_t max_pages() const { return max_; }
  uint32_t block_count();

  // FREELIST_GROW: grows and returns the reply to send.
  FwCommand grow_request();
  // One list of a FREELISTS_RECONSTRUCTION (the caller replies once for the whole request).
  void reconstruct();
  // DESTROY_FREE_LIST, firmware part. `drain` processes the pending FWCCB commands between the two tries.
  [[nodiscard]] GpuStatus cleanup(PvrRogueFwRuntime& runtime, IFwccbHandler& drain);

  // Section 15, hard reset step 4: the firmware object written again from the host state (the list entries are user memory and stay).
  void write_object();

  // HWRT data that use this list as their local list (reconstruction resets them). Non-owning: an HWRT data set removes itself before it goes.
  [[nodiscard]] bool add_hwrt(const PvrRogueFwObject* hwrt_data);
  void remove_hwrt(const PvrRogueFwObject* hwrt_data);

 private:
  struct Block {
    uint32_t pages = 0;
    List<driver::DmaBuffer> chunks;   // pages in physically contiguous chunks of up to kChunkPages
    explicit Block(allocators::IAllocator& allocator) : chunks(allocator) {}
  };
  static constexpr uint32_t kChunkPages = 16;

  [[nodiscard]] bool grow_locked(uint32_t pages);
  [[nodiscard]] bool insert_locked(const Block& block);
  void write_object_locked();

  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;
  SharedPointer<PvrRogueBuffer> list_;
  uint64_t list_offset_ = 0;          // of the list base inside the BO
  uint64_t gpu_address_ = 0;
  uint32_t max_ = 0, grow_ = 0, threshold_ = 0, current_ = 0, ready_ = 0, id_ = 0;
  bool below_4g_ = false;
  PvrRogueFwObject object_;
  List<UniquePointer<Block>> blocks_;
  List<const PvrRogueFwObject*> hwrt_;
};

}  // namespace hardware::pvr_rogue
