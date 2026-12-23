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

// The life cycle of guest-backed memory on a VMware SVGA device (Svga.md 7.1 step 16, 7.2 step 2, 9.3, 9.4, 15): the object tables, and memory objects
// (MOBs) defined, destroyed and freed in the order the device needs.
//
// Object tables (setup_otables(), 7.1 step 16): one zeroed buffer per table of plan_otables() (the device sees each through its own page table, so
// the tables need not be one contiguous block), depth PT64_0 for one page, PT64_1 above, PT64_2 only with SVGA_CAP2_OTABLE_PTDEPTH_2; then
// SET_OTABLE_BASE64 {type, root, size, valid 0, depth}. take_down() (7.2 step 2) destroys every live MOB, sends SET_OTABLE_BASE {type, 0, 0, 0,
// INVALID} for each table, waits for a fence behind them and only then frees the tables and their page tables. grow_otable() (SVGA_CAP2_GROW_OTABLE)
// moves a table to a larger zeroed area holding the old contents at its start, with GROW_OTABLE {.., valid = old size}; the old area is freed after
// a fence. Growing the MOB table raises the MOB id limit.
//
// MOBs: create() allocates zeroed device memory, create_from_pages() takes the caller's pages. The page table (9.3; PT64 formats, this kernel is
// 64-bit) is written and cleaned to memory before DEFINE_GB_MOB64 enters the stream, so the device finds it written. destroy() sends DESTROY_GB_MOB,
// emits a fence behind it and retires the MOB: its page table and owned pages are freed by reclaim() only once that fence has passed (9.3: "must not
// free or reuse a MOB's pages, or its page-table pages, until the destroy command has executed"). Pages given by the caller are the caller's: it
// frees them after the fence destroy() returns.
//
// Limits: MOB ids below the entries of the MOB table (53032, Linux's count); one MOB at most SVGA_REG_MOB_MAX_SIZE, at most a depth-2 table (1 GiB),
// and a size that fits DEFINE_GB_MOB64's 32-bit sizeInBytes. The guest-backed memory size is a working-set hint (9.3), not a limit: resident_bytes()
// and over_budget() report it, nothing is refused for it.
//
// A destroy whose fence never passes (the device was lost) leaves the MOB retiring: its memory is freed by release_all() or the destructor, which
// run only after the device was shut down (7.2 steps 4-6) or reset, when it no longer reads guest memory.
//
// Thread-safe: one lock around the bookkeeping and the commands of one call. Lock order: this lock, then the fences' emit lock, then the sink's locks.
// Never call in here from inside the sink (the command-buffer engine calls create_from_pages() and destroy() with its own lock released).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdPool.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaMob.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vmw_svga {

enum class MobLifeStatus : uint8_t {
  Ok,
  NotStarted,     // start() did not run, MOBs are not usable, or the OTables are not set up
  Unsupported,    // GROW_OTABLE without SVGA_CAP2_GROW_OTABLE, or a smaller table
  AlreadySetUp,   // setup_otables() twice
  NoId,           // every MOB id is in use
  Empty,          // no pages
  TooLarge,       // above SVGA_REG_MOB_MAX_SIZE, a depth-2 table or 4 GiB
  NoMemory,
  NotLive,        // not a live MOB of this manager
  SinkFailed,     // a command could not be written
  FenceFailed,    // the fence behind a command could not be emitted, or did not pass in time
};
const char* mob_life_status_name(MobLifeStatus status);

// A MOB of the manager. The pointer stays valid until destroy() (after it, only `fence` and `retiring` may be read by the manager).
struct VmwSvgaMob {
  uint32_t id = 0;
  MobTable table;
  driver::DmaBuffer table_pages;   // the page-table pages (none at depth 0)
  driver::DmaBuffer data;          // the pages, when the manager allocated them
  uint64_t fence = 0;              // the destroy's fence while retiring
  bool retiring = false;

  uint64_t size_bytes() const { return table.size_bytes; }
  // The CPU view of owned pages (empty for caller pages).
  ByteView view() const { return data.view(); }
};

class VmwSvgaMobs {
 public:
  static constexpr uint32_t kMaxMobIds = 65536;
  static constexpr uint64_t kWaitUs = VmwSvgaFences::kDefaultWaitUs;

  VmwSvgaMobs(allocators::IAllocator& allocator, IVmwSvgaCommandSink& sink, VmwSvgaFences& fences)
      : allocator_(allocator), sink_(sink), fences_(fences), mobs_(allocator) {}
  ~VmwSvgaMobs() { release_all(); }
  VmwSvgaMobs(const VmwSvgaMobs&) = delete;
  VmwSvgaMobs& operator=(const VmwSvgaMobs&) = delete;

  // NotStarted if MOBs are not usable on this device (7.1 step 11).
  [[nodiscard]] MobLifeStatus start(const VmwSvgaDeviceInfo& info);
  // 7.1 step 16. On failure nothing stays set or allocated (tables already given to the device are taken down again).
  [[nodiscard]] MobLifeStatus setup_otables();
  bool otables_set() const;
  // 7.2 step 2 (and suspend): every live MOB destroyed, the OTables taken down, all freed once a fence behind it passed.
  [[nodiscard]] MobLifeStatus take_down();
  // Forgets and frees everything without a command: only after the device was shut down or reset.
  void release_all();

  // SVGA_CAP2_GROW_OTABLE: table `type` grows to `entries` entries.
  [[nodiscard]] MobLifeStatus grow_otable(uint32_t type, uint32_t entries);
  // The table of `type` as set on the device (size 0 if it is not set).
  MobTable otable(uint32_t type) const;
  uint32_t otable_entries(uint32_t type) const;

  // A MOB of `bytes` (rounded up to pages) of zeroed device memory.
  [[nodiscard]] MobLifeStatus create(uint64_t bytes, VmwSvgaMob** out);
  // A MOB over the caller's pages (page numbers: bus address / 4096, in order).
  [[nodiscard]] MobLifeStatus create_from_pages(ArrayView<const uint64_t> ppns, VmwSvgaMob** out);
  // DESTROY_GB_MOB and a fence; the MOB is retired. `fence` (if given) receives that fence: caller pages may be freed once it passed.
  [[nodiscard]] MobLifeStatus destroy(VmwSvgaMob* mob, uint64_t* fence = nullptr);
  // Frees the retired MOBs whose fence passed. Returns how many.
  uint32_t reclaim();
  // Waits for a fence of this manager's (destroy()'s).
  [[nodiscard]] driver::FenceStatus wait(uint64_t fence, uint64_t timeout_us = kWaitUs) { return fences_.wait(fence, timeout_us); }

  uint32_t live() const;
  uint32_t retiring() const;
  uint32_t id_limit() const;
  uint64_t resident_bytes() const;
  bool over_budget() const;

 private:
  struct OTable {
    driver::DmaBuffer memory;
    driver::DmaBuffer table_pages;
    MobTable table;
    uint32_t entries = 0;
    bool set = false;
  };
  [[nodiscard]] MobLifeStatus send_locked(ConstByteView commands);
  [[nodiscard]] MobLifeStatus define_locked(VmwSvgaMob& mob);
  // A page table for `ppns` into `pages` (allocated here).
  [[nodiscard]] MobLifeStatus build_table(ArrayView<const uint64_t> ppns, uint32_t max_depth, driver::DmaBuffer& pages, MobTable& table);
  [[nodiscard]] MobLifeStatus place_otable(uint32_t type, uint64_t bytes, OTable& out);
  void reclaim_locked(uint32_t* freed);
  void clear_otables_locked();

  allocators::IAllocator& allocator_;
  IVmwSvgaCommandSink& sink_;
  VmwSvgaFences& fences_;
  mutable kernel::Mutex mutex_;
  Hive<VmwSvgaMob> mobs_;
  VmwSvgaIdPool<kMaxMobIds> ids_;
  OTable otables_[OTablePlan::kMaxTables];
  OTablePlan plan_;
  bool started_ = false;
  bool otables_set_ = false;
  bool grow_ = false;
  uint32_t max_otable_depth_ = 1;
  uint32_t mob_max_bytes_ = 0;
  uint64_t budget_bytes_ = 0;
  uint64_t resident_ = 0;
  uint32_t live_ = 0;
  uint32_t retiring_ = 0;
};

}  // namespace hardware::vmw_svga
