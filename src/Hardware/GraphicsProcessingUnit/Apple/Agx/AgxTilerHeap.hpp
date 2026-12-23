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

// The tiler heap, the TVB buffer manager (Agx.md 10.13; Agx.Firmware.md 5 and 13.1, 13.4).
//
// AgxTilerHeap is one user queue's heap of 128 KiB blocks (four 32 KiB pages) for binned geometry: Info (private heap) naming the page and
// block lists (the VM's firmware-private kernel heap), BlockControl and Counter (shared heap) and Stats (shared heap, reset = 1). Blocks are
// allocated GPU-only in the VM's GPU-shared kernel heap, 32 KiB aligned so that the page numbers (address >> 15) cover them. Before each
// render, prepare_render() grows the heap from the firmware's statistics and to the render's minimum, takes a buffer-manager slot while
// renders are in flight (preferring the previous one) and says whether an InitBuffer must precede the vertex pass (slot changed, or the
// heap grew since the firmware was last told its size). GrowTVB (the firmware ran out during a vertex pass) adds ten blocks.
//
// AgxScene holds one render's buffers (10.13 table): the Scene structure (shared heap), user buffer, heap metadata, tile map, preemption
// buffer, the heap's TPC (reused while large enough), the cluster tile maps and metadata on multi-cluster chips, and the G14X control word.
//
// Thread-safe: the buffer manager's mutex guards the slots and every heap's in-flight count; a heap's own mutex guards its blocks and the
// firmware structures. Lock order manager, then heap (GrowTVB looks the heap up and grows it under the manager's lock, so a heap is never
// freed while it grows).
#pragma once
#include <stdint.h>
#include "AgxChipConfig.hpp"
#include "AgxFirmwareSpace.hpp"
#include "AgxFirmwareStruct.hpp"
#include "AgxTiling.hpp"
#include "AgxVm.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::agx {

namespace tvb {
inline constexpr uint32_t kPageShift = 15;
inline constexpr uint64_t kPageBytes = uint64_t{1} << kPageShift;                 // 32 KiB
inline constexpr uint32_t kPagesPerBlock = 4;
inline constexpr uint64_t kBlockBytes = kPageBytes * kPagesPerBlock;               // 128 KiB
inline constexpr uint64_t kMaxBytes = 862322688;
inline constexpr uint32_t kMaxBlocks = static_cast<uint32_t>(kMaxBytes / kBlockBytes);   // 6579
inline constexpr uint32_t kMaxPages = kMaxBlocks * kPagesPerBlock;                 // 26316
inline constexpr uint32_t kMaxBlocksNomemless = static_cast<uint32_t>(kMaxBytes / 3 / kBlockBytes);   // 2193
inline constexpr uint32_t kMaxPagesNomemless = kMaxBlocksNomemless * kPagesPerBlock;  // 8772
inline constexpr uint32_t kInitialBlocks = 8;      // initial_tvb_size, the reference's module parameter default
inline constexpr uint32_t kGrowTvbBlocks = 10;     // added on a GrowTVB event
inline constexpr uint32_t kSlots = 127;            // buffer-manager slots
inline constexpr uint32_t kNoSlot = 0xFFFFFFFFu;
inline constexpr uint32_t kInfoUnk80 = 1;
inline constexpr uint64_t kUserBufferBytes = 0x80, kUserBufferClusteredBytes = 0x10080;
inline constexpr uint64_t kHeapMetaBytes = 0x200;
inline constexpr uint64_t kMetaAlign = 0x80;
// The heap's kernel buffer that Run{Vertex,Fragment} `unk_buffer_buf` names: 0x40 zero bytes in the shared heap (taken from the reference
// driver, the document gives only the field: see the status file).
inline constexpr uint64_t kKernelBufferBytes = 0x40;
}  // namespace tvb

class AgxTilerHeap;

// The GPU-wide buffer-manager slots and their owners.
class AgxBufferManager {
 public:
  AgxBufferManager();
  AgxBufferManager(const AgxBufferManager&) = delete;
  AgxBufferManager& operator=(const AgxBufferManager&) = delete;

  // GrowTVB (10.13): the heap that holds `slot` grows by 10 blocks. NotFound when no heap holds it (a late event), OutOfMemory or the
  // absolute limit as for any growth. The caller answers with GrowTVBAck either way.
  [[nodiscard]] Status grow(uint32_t slot);
  AgxTilerHeap* owner(uint32_t slot);
  uint32_t free_count();

 private:
  friend class AgxTilerHeap;
  // (lock_ held)
  [[nodiscard]] Status acquire_locked(AgxTilerHeap* heap, uint32_t preferred, uint32_t* slot);
  void release_locked(uint32_t slot);

  kernel::Mutex lock_;
  AgxTilerHeap* owners_[tvb::kSlots] = {};
  uint8_t free_order_[tvb::kSlots] = {};   // free slots, least recently released first
  uint32_t free_count_ = 0;
};

struct AgxTilerHeapConfig {
  const ChipConfig* chip = nullptr;   // preemption and clustering sizes
  uint32_t clusters = 1;              // the chip's cluster count
  uint32_t initial_blocks = tvb::kInitialBlocks;
};

// What a render needs from the heap (10.13, 10.14 step 1).
struct AgxRenderBinding {
  uint32_t slot = tvb::kNoSlot;
  bool init_buffer = false;    // put an InitBuffer before RunVertex
  uint32_t block_count = 0;
  uint64_t info_gpu = 0;
};

class AgxTilerHeap {
 public:
  AgxTilerHeap(AgxFirmwareSpace& space, AgxVm& vm, AgxBufferManager& manager, allocators::IAllocator& allocator, fw::Combination combination)
      : space_(space), vm_(vm), manager_(manager), blocks_(allocator), retired_tpcs_(allocator), combination_(combination) {}
  ~AgxTilerHeap() { (void)destroy(); }
  AgxTilerHeap(const AgxTilerHeap&) = delete;
  AgxTilerHeap& operator=(const AgxTilerHeap&) = delete;

  // Allocates the structures and the initial blocks (at queue creation). Invalid for a missing chip or a second call; OutOfMemory leaves
  // nothing allocated.
  [[nodiscard]] Status create(const AgxTilerHeapConfig& config);
  // Frees everything. Busy while renders are in flight (they hold a slot).
  [[nodiscard]] Status destroy();
  bool created() const { return info_.valid(); }

  // Step 1 of a render: grow from Stats (if 2 x used pages / 4 blocks, capped at the nomemless limit, exceed the heap, to 3 x used / 4,
  // capped the same), then to `min_blocks`; take a slot. OutOfMemory past the absolute limit or when memory runs out; Busy when all 127
  // slots are held (the caller waits for a render to finish). Each Ok must be matched by render_retired().
  [[nodiscard]] Status prepare_render(uint32_t min_blocks, AgxRenderBinding* out);
  // After the render was queued: Counter count + 1.
  void render_queued();
  // The render completed, failed or was never queued: the slot is given back when no render is left in flight.
  void render_retired();
  // GrowTVB (the firmware ran out during a vertex pass): ten more blocks.
  [[nodiscard]] Status sync_grow();
  // At least `blocks` blocks. Ok when there are already that many. OutOfMemory past the limit (nothing added).
  [[nodiscard]] Status ensure_blocks(uint32_t blocks, bool* grew = nullptr);

  uint32_t block_count() const;
  uint32_t in_flight() const;
  uint32_t slot() const;
  uint64_t info_gpu() const { return info_.gpu; }
  uint64_t stats_gpu() const { return stats_.gpu; }
  uint64_t counter_gpu() const { return counter_.gpu; }
  uint64_t kernel_buffer_gpu() const { return kernel_buffer_.gpu; }
  uint64_t block_control_gpu() const { return block_control_.gpu; }
  uint64_t page_list_gpu() const { return page_list_.gpu; }
  uint64_t block_list_gpu() const { return block_list_.gpu; }
  uint64_t block_gpu(uint32_t block) const;
  // The per-render preemption sizes (10.13): pN = preemptN_size x (clusters + 1 on multi-cluster chips, else 1).
  uint64_t preempt_size(uint32_t n) const { return n < 3 ? preempt_sizes_[n] : 0; }
  uint32_t clusters() const { return clusters_; }
  const ChipConfig* chip() const { return chip_; }

  // The heap's TPC buffer (10.13): at least `bytes` rounded up to 16 KiB, in the VM's firmware-private heap, reused while large enough. A
  // replaced one is freed once no render is in flight.
  [[nodiscard]] Status tpc(uint64_t bytes, uint64_t* gpu);

 private:
  friend class AgxBufferManager;
  [[nodiscard]] Status grow_locked(uint32_t blocks);   // (lock_ held)
  void write_info_counts_locked();
  void free_all_locked();
  void free_retired_tpcs();

  AgxFirmwareSpace& space_;
  AgxVm& vm_;
  AgxBufferManager& manager_;
  mutable kernel::Mutex lock_;
  List<uint64_t> blocks_;            // GPU address of each block
  List<AgxAllocation> retired_tpcs_;
  fw::Combination combination_;
  const ChipConfig* chip_ = nullptr;
  uint32_t clusters_ = 1;
  uint64_t preempt_sizes_[3] = {};
  AgxAllocation info_, block_control_, counter_, stats_, kernel_buffer_, page_list_, block_list_, tpc_;
  uint32_t bound_blocks_ = 0;        // the block count the firmware was last given (Info while idle, or InitBuffer)
  uint32_t info_blocks_ = 0;         // the block count Info holds
  // Guarded by the manager's lock.
  uint32_t in_flight_ = 0;
  uint32_t slot_ = tvb::kNoSlot, previous_slot_ = tvb::kNoSlot;
};

// InitBuffer (Agx.Firmware.md 5.6, 13.4): tag 6, VM slot, buffer slot, 0, block count, Info address, the stamp value of the RunVertex
// that follows.
void agx_write_init_buffer(AgxFwView& command, uint32_t vm_slot, const AgxRenderBinding& binding, uint32_t stamp_value);

// One render's buffers (10.13).
class AgxScene {
 public:
  AgxScene(AgxFirmwareSpace& space, AgxVm& vm, fw::Combination combination) : space_(space), vm_(vm), combination_(combination) {}
  ~AgxScene() { release(); }
  AgxScene(const AgxScene&) = delete;
  AgxScene& operator=(const AgxScene&) = delete;

  // Allocates and writes them for a render with tiling `info` on `heap`. OutOfMemory leaves nothing allocated; Invalid for a heap that
  // was not created or a multi-cluster render on a chip without a clustering configuration.
  [[nodiscard]] Status create(AgxTilerHeap& heap, const AgxTileInfo& info);
  void release();
  bool created() const { return scene_.valid(); }

  uint64_t scene_gpu() const { return scene_.gpu; }
  uint64_t user_buffer_gpu() const { return user_buffer_.gpu; }
  uint64_t heap_meta_gpu() const { return heap_meta_.gpu; }
  uint64_t tilemap_gpu() const { return tilemap_.gpu; }
  uint64_t preempt_gpu() const { return preempt_.gpu; }
  uint64_t preempt2_offset() const { return preempt2_off_; }
  uint64_t preempt3_offset() const { return preempt3_off_; }
  uint64_t tpc_gpu() const { return tpc_gpu_; }
  uint64_t tpc_size() const { return tpc_size_; }
  uint64_t cluster_tilemaps_gpu() const { return cluster_tilemaps_.gpu; }
  uint64_t cluster_meta_gpu() const { return cluster_meta_.gpu; }
  // Offsets of metadata 1 to 4 in the cluster metadata buffer.
  uint64_t meta_offset(uint32_t n) const { return n >= 1 && n <= 4 ? meta_off_[n - 1] : 0; }
  uint64_t control_word_gpu() const { return control_word_.gpu; }
  uint64_t aux_framebuffer_gpu() const { return aux_fb_.gpu; }

 private:
  AgxFirmwareSpace& space_;
  AgxVm& vm_;
  fw::Combination combination_;
  AgxAllocation scene_, user_buffer_, heap_meta_, tilemap_, preempt_, cluster_tilemaps_, cluster_meta_, control_word_, aux_fb_;
  uint64_t preempt2_off_ = 0, preempt3_off_ = 0, meta_off_[4] = {};
  uint64_t tpc_gpu_ = 0, tpc_size_ = 0;
};

}  // namespace hardware::agx
