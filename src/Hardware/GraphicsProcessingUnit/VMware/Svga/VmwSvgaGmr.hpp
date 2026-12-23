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

// Guest memory regions (GMRs) of a VMware SVGA device (Svga.md 5.2, 9.1, 9.2): numbered lists of guest pages that the legacy 2D and 3D commands reach
// through an SVGAGuestPtr {gmrId, offset}.
//
//   GMR2 (SVGA_CAP_GMR2, commands): DEFINE_GMR2 {id, numPages} creates the region with numPages slots; REMAP_GMR2 {id, flags, offsetPages, numPages}
//   followed by the page numbers fills slots (PPN32 when every page number of the command fits 32 bits, else PPN64; SINGLE_PPN points a range at one
//   page); DEFINE_GMR2 {id, 0} destroys it. A remap carries at most 31 KiB of page numbers (3968 PPN64 or 7936 PPN32 entries), as Linux sends, so the
//   command stays below SVGA_CB_MAX_COMMAND_SIZE. The commands are ordered with the rest of the stream: the pages of a destroyed region stay in use
//   until the fence destroy() returns has passed.
//   GMR version 1 (SVGA_CAP_GMR without GMR2, registers): a chain of descriptor pages {ppn, numPages} in memory below 4 GiB, with a link {ppn, 0} in
//   the last slot of a full page and {0, 0} at the end, given by SVGA_REG_GMR_ID then SVGA_REG_GMR_DESCRIPTOR under the register lock. The device
//   reads the chain during the write, so the descriptor pages are freed at once. Every slot the device reads (data, links and the end marker) counts
//   against SVGA_REG_GMR_MAX_DESCRIPTOR_LENGTH. Writing GMR_DESCRIPTOR = 0 deletes the region and invalidates every pointer into it at once, so
//   destroy() first waits for a fence behind everything already sent; the pages are free when it returns. A version-1 region is defined whole: it has
//   no partial remap (remap() and fill() answer Unsupported).
//
// Budgets: ids below SVGA_REG_GMR_MAX_IDS (at most kMaxIds); with GMR2 the pages of all regions together at most SVGA_REG_GMRS_MAX_PAGES (9.2).
// Thread-safe: one lock around the bookkeeping and the commands of one call (lock order: this lock, then the sink's and the fences' locks).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdPool.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisterFile.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::vmw_svga {

// REMAP_GMR2 flags (Svga.md 9.2).
inline constexpr uint32_t kRemapGmr2Ppn32 = 0;
inline constexpr uint32_t kRemapGmr2ViaGmr = 1;
inline constexpr uint32_t kRemapGmr2Ppn64 = 2;
inline constexpr uint32_t kRemapGmr2SinglePpn = 4;

enum class GmrKind : uint8_t { None, Version1, Gmr2 };

enum class GmrStatus : uint8_t {
  Ok,
  NotStarted,          // start() did not run or found no GMR support
  Unsupported,         // a partial remap of a version-1 region
  NoId,                // every id below SVGA_REG_GMR_MAX_IDS is in use
  OverBudget,          // more pages than SVGA_REG_GMRS_MAX_PAGES allows in all regions together
  Empty,               // no pages
  BadPage,             // version 1: a page number 0 (it ends the list) or at or above 2^32
  TooManyDescriptors,  // version 1: the chain is longer than SVGA_REG_GMR_MAX_DESCRIPTOR_LENGTH
  OutOfRange,          // slots past the end of the region
  UnknownId,           // not a region of this object
  NoMemory,
  SinkFailed,          // the command could not be written
  FenceFailed,         // the fence behind the commands could not be emitted or did not pass
};
const char* gmr_status_name(GmrStatus status);

// Entries of one REMAP_GMR2 (31 KiB of page numbers, Svga.md 9.2).
constexpr uint32_t gmr2_remap_entries(bool wide) { return (31u * 1024) / (wide ? 8u : 4u); }

// Version-1 descriptor chains (5.2): the {ppn, numPages} runs of `ppns` (consecutive page numbers merged), the descriptor pages they take and the slots
// the device reads.
struct GmrDescriptorPlan {
  uint64_t runs = 0;
  uint64_t pages = 0;
  uint64_t slots = 0;   // runs + links + the end marker
};
[[nodiscard]] GmrStatus plan_gmr_descriptors(ArrayView<const uint64_t> ppns, GmrDescriptorPlan& out);
// Writes the chain into `memory` (plan.pages * 4096 bytes) whose first page has page number `first_ppn` (the pages are consecutive).
[[nodiscard]] GmrStatus write_gmr_descriptors(ArrayView<const uint64_t> ppns, const GmrDescriptorPlan& plan, ByteView memory, uint64_t first_ppn);

class VmwSvgaGmrs {
 public:
  static constexpr uint32_t kMaxIds = 4096;

  // `sink` takes GMR2 commands; `fences` orders destruction (either may be null: GMR2 then cannot start, a version-1 destroy does not wait).
  VmwSvgaGmrs(VmwSvgaRegisterFile& registers, allocators::IAllocator& allocator, IVmwSvgaCommandSink* sink, VmwSvgaFences* fences)
      : registers_(registers), allocator_(allocator), sink_(sink), fences_(fences), scratch_(allocator) {}
  VmwSvgaGmrs(const VmwSvgaGmrs&) = delete;
  VmwSvgaGmrs& operator=(const VmwSvgaGmrs&) = delete;

  // GMR2 if the device has it and a sink was given, else version 1 with SVGA_CAP_GMR, else NotStarted.
  [[nodiscard]] GmrStatus start(const VmwSvgaDeviceInfo& info);
  // Forgets every region (the device is being shut down or was reset; nothing is sent).
  void stop();
  GmrKind kind() const { return kind_; }
  uint32_t id_limit() const { return ids_.limit(); }
  uint32_t page_budget() const { return page_budget_; }
  uint32_t pages_in_use() const;
  uint32_t regions() const;
  // The slots of region `id` (0 if it is not one).
  uint32_t pages(uint32_t id) const;

  // A new region mapping `ppns` (page numbers, bus address / 4096) in order. `id` receives its id.
  [[nodiscard]] GmrStatus define(ArrayView<const uint64_t> ppns, uint32_t* id);
  // GMR2: slots first_page .. first_page + ppns.size() - 1 of region `id` now map `ppns`.
  [[nodiscard]] GmrStatus remap(uint32_t id, uint32_t first_page, ArrayView<const uint64_t> ppns);
  // GMR2: `count` slots from `first_page` all map page `ppn` (SINGLE_PPN: a scratch page behind an unused range).
  [[nodiscard]] GmrStatus fill(uint32_t id, uint32_t first_page, uint32_t count, uint64_t ppn);
  // Destroys region `id`. `fence` (if given) receives the fence to wait for before its pages may be freed or reused (0: they are free now).
  [[nodiscard]] GmrStatus destroy(uint32_t id, uint64_t* fence);

 private:
  [[nodiscard]] GmrStatus send_locked(ConstByteView commands);
  [[nodiscard]] GmrStatus remap_locked(uint32_t id, uint32_t first_page, ArrayView<const uint64_t> ppns);
  [[nodiscard]] GmrStatus define_v1_locked(uint32_t id, ArrayView<const uint64_t> ppns);
  [[nodiscard]] GmrStatus emit_fence(uint64_t* fence);

  VmwSvgaRegisterFile& registers_;
  allocators::IAllocator& allocator_;
  IVmwSvgaCommandSink* sink_;
  VmwSvgaFences* fences_;
  mutable kernel::Mutex mutex_;
  ByteBuffer scratch_;   // one command at a time (lock held)
  VmwSvgaIdPool<kMaxIds> ids_;
  uint32_t slots_[kMaxIds] = {};
  GmrKind kind_ = GmrKind::None;
  uint32_t page_budget_ = 0;
  uint32_t pages_used_ = 0;
  uint32_t max_descriptors_ = 0;
};

}  // namespace hardware::vmw_svga
