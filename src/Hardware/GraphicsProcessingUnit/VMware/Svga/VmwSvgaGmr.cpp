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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaGmr.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr uint64_t kPageBytes = 4096;
constexpr uint64_t kSlotsPerDescriptorPage = kPageBytes / layout::SVGAGuestMemDescriptor::kBytes;   // 512
static_assert(layout::SVGAGuestMemDescriptor::kBytes == 8 && layout::SVGAFifoCmdDefineGMR2::kBytes == 8 && layout::SVGAFifoCmdRemapGMR2::kBytes == 16);
// The largest command: id, remap header, 31 KiB of page numbers.
constexpr uint64_t kScratchBytes = 4 + layout::SVGAFifoCmdRemapGMR2::kBytes + 31u * 1024;

// A 2D command {id, body} in `buffer`, as bytes for the sink (empty if it does not fit, which the callers' sizes rule out).
ConstByteView command(ByteView buffer, uint32_t id, ArrayView<const uint32_t> body) {
  VmwSvgaCommandWriter writer(buffer);
  if (!writer.command_2d(id, body)) [[unlikely]] return {};
  return writer.written();
}

bool fits32(ArrayView<const uint64_t> ppns) {
  uint64_t any_high = 0;
  for (const uint64_t ppn : ppns) any_high |= ppn >> 32;
  return any_high == 0;
}
}  // namespace

const char* gmr_status_name(GmrStatus status) {
  switch (status) {
    case GmrStatus::Ok: return "ok";
    case GmrStatus::NotStarted: return "GMRs not available";
    case GmrStatus::Unsupported: return "partial remap of a version-1 GMR";
    case GmrStatus::NoId: return "no free GMR id";
    case GmrStatus::OverBudget: return "GMR page budget exceeded";
    case GmrStatus::Empty: return "GMR without pages";
    case GmrStatus::BadPage: return "page number not describable in a GMR descriptor";
    case GmrStatus::TooManyDescriptors: return "GMR descriptor chain too long";
    case GmrStatus::OutOfRange: return "GMR slots out of range";
    case GmrStatus::UnknownId: return "unknown GMR id";
    case GmrStatus::NoMemory: return "out of memory";
    case GmrStatus::SinkFailed: return "GMR command could not be written";
    case GmrStatus::FenceFailed: return "GMR fence failed";
  }
  return "unknown";
}

GmrStatus plan_gmr_descriptors(ArrayView<const uint64_t> ppns, GmrDescriptorPlan& out) {
  out = GmrDescriptorPlan{};
  if (ppns.empty()) [[unlikely]] return GmrStatus::Empty;
  uint64_t runs = 0;
  uint64_t previous = 0;
  uint32_t run_pages = 0;
  for (const uint64_t ppn : ppns) {
    if (ppn == 0 || ppn > 0xFFFFFFFFu) [[unlikely]] return GmrStatus::BadPage;
    // A run continues while the pages are consecutive and its count stays a 32-bit number.
    const bool extends = runs != 0 && ppn == previous + 1 && run_pages != 0xFFFFFFFFu;
    runs += !extends;
    run_pages = extends ? run_pages + 1 : 1;
    previous = ppn;
  }
  out.runs = runs;
  out.pages = (runs + (kSlotsPerDescriptorPage - 2)) / (kSlotsPerDescriptorPage - 1);   // 511 runs per page, then a link or the end marker
  out.slots = runs + (out.pages - 1) + 1;
  return GmrStatus::Ok;
}

GmrStatus write_gmr_descriptors(ArrayView<const uint64_t> ppns, const GmrDescriptorPlan& plan, ByteView memory, uint64_t first_ppn) {
  if (plan.pages == 0 || memory.size() != plan.pages * kPageBytes) [[unlikely]] return GmrStatus::NoMemory;
  if (first_ppn == 0 || first_ppn > 0xFFFFFFFFu - plan.pages) [[unlikely]] return GmrStatus::BadPage;
  ByteWriter writer(memory);
  uint64_t page = 0, slot = 0;
  auto put = [&](uint32_t ppn, uint32_t count) {
    writer.le32(ppn);
    writer.le32(count);
    ++slot;
  };
  auto next_slot = [&] {
    // The last slot of a page that is not the last one is the link to the next page.
    if (slot == kSlotsPerDescriptorPage - 1 && page + 1 < plan.pages) {
      put(static_cast<uint32_t>(first_ppn + page + 1), 0);
      ++page;
      slot = 0;
    }
  };
  uint32_t run_start = 0, run_pages = 0;
  for (const uint64_t ppn : ppns) {
    if (run_pages != 0 && ppn == uint64_t{run_start} + run_pages && run_pages != 0xFFFFFFFFu) {
      ++run_pages;
      continue;
    }
    if (run_pages != 0) {
      next_slot();
      put(run_start, run_pages);
    }
    run_start = static_cast<uint32_t>(ppn);
    run_pages = 1;
  }
  next_slot();
  put(run_start, run_pages);
  put(0, 0);   // the end
  writer.zeros(writer.space());
  if (!writer.ok() || page + 1 != plan.pages) [[unlikely]] return GmrStatus::NoMemory;
  return GmrStatus::Ok;
}

GmrStatus VmwSvgaGmrs::start(const VmwSvgaDeviceInfo& info) {
  kernel::ScopedMutex guard(mutex_);
  kind_ = GmrKind::None;
  pages_used_ = 0;
  for (uint32_t& s : slots_) s = 0;
  if (info.has(reg::kCapGmr2) && sink_ != nullptr) {
    kind_ = GmrKind::Gmr2;
    page_budget_ = info.gmr_max_pages;
  } else if (info.has(reg::kCapGmr)) {
    kind_ = GmrKind::Version1;
    page_budget_ = 0xFFFFFFFFu;   // (version 1 limits the descriptors, not the pages)
  } else {
    ids_.reset(0);
    return GmrStatus::NotStarted;
  }
  max_descriptors_ = info.gmr_max_descriptor_length;
  ids_.reset(info.gmr_max_ids);
  if (kind_ == GmrKind::Gmr2 && (scratch_.clear(), !scratch_.reserve_more(kScratchBytes))) [[unlikely]] {
    kind_ = GmrKind::None;
    ids_.reset(0);
    return GmrStatus::NoMemory;
  }
  if (ids_.limit() == 0) [[unlikely]] {
    kind_ = GmrKind::None;
    return GmrStatus::NotStarted;
  }
  return GmrStatus::Ok;
}

void VmwSvgaGmrs::stop() {
  kernel::ScopedMutex guard(mutex_);
  kind_ = GmrKind::None;
  ids_.reset(0);
  for (uint32_t& s : slots_) s = 0;
  pages_used_ = 0;
}

uint32_t VmwSvgaGmrs::pages_in_use() const {
  kernel::ScopedMutex guard(mutex_);
  return pages_used_;
}

uint32_t VmwSvgaGmrs::regions() const {
  kernel::ScopedMutex guard(mutex_);
  return ids_.used();
}

uint32_t VmwSvgaGmrs::pages(uint32_t id) const {
  kernel::ScopedMutex guard(mutex_);
  return ids_.allocated(id) ? slots_[id] : 0;
}

GmrStatus VmwSvgaGmrs::send_locked(ConstByteView commands) {
  if (sink_ == nullptr || commands.empty() || !sink_->submit_commands(commands)) [[unlikely]] return GmrStatus::SinkFailed;
  return GmrStatus::Ok;
}

GmrStatus VmwSvgaGmrs::emit_fence(uint64_t* fence) {
  if (fences_ == nullptr) {
    *fence = 0;
    return GmrStatus::Ok;
  }
  if (fences_->emit(fence) != FenceEmitStatus::Ok) [[unlikely]] return GmrStatus::FenceFailed;
  return GmrStatus::Ok;
}

GmrStatus VmwSvgaGmrs::remap_locked(uint32_t id, uint32_t first_page, ArrayView<const uint64_t> ppns) {
  uint64_t done = 0;
  while (done < ppns.size()) {
    // PPN32 when the whole command fits 32-bit numbers (half the bytes), else PPN64.
    const uint64_t left = ppns.size() - done;
    uint64_t count = left < gmr2_remap_entries(false) ? left : gmr2_remap_entries(false);
    bool wide = !fits32(ppns.subview(done, count));
    if (wide && count > gmr2_remap_entries(true)) count = gmr2_remap_entries(true);
    const ArrayView<const uint64_t> part = ppns.subview(done, count);
    scratch_.clear();
    if (!scratch_.append_unwritten(4 + layout::SVGAFifoCmdRemapGMR2::kBytes + count * (wide ? 8 : 4))) [[unlikely]] return GmrStatus::NoMemory;
    ByteWriter out(scratch_.writable_view());
    out.le32(cmd::kRemapGmr2);
    out.le32(id);
    out.le32(wide ? kRemapGmr2Ppn64 : kRemapGmr2Ppn32);
    out.le32(static_cast<uint32_t>(first_page + done));
    out.le32(static_cast<uint32_t>(count));
    for (const uint64_t ppn : part) {
      if (wide) out.le64(ppn);
      else out.le32(static_cast<uint32_t>(ppn));
    }
    if (!out.ok()) [[unlikely]] return GmrStatus::NoMemory;
    const GmrStatus sent = send_locked(scratch_.view());
    if (sent != GmrStatus::Ok) [[unlikely]] return sent;
    done += count;
  }
  return GmrStatus::Ok;
}

GmrStatus VmwSvgaGmrs::define_v1_locked(uint32_t id, ArrayView<const uint64_t> ppns) {
  GmrDescriptorPlan plan;
  const GmrStatus planned = plan_gmr_descriptors(ppns, plan);
  if (planned != GmrStatus::Ok) [[unlikely]] return planned;
  if (max_descriptors_ != 0 && plan.slots > max_descriptors_) [[unlikely]] return GmrStatus::TooManyDescriptors;
  driver::DmaBuffer chain;   // read by the device during the register write, freed when this returns
  if (!chain.allocate(allocator_, plan.pages * kPageBytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return GmrStatus::NoMemory;
  const uint64_t first_ppn = chain.bus() / kPageBytes;
  const GmrStatus written = write_gmr_descriptors(ppns, plan, chain.view(), first_ppn);
  if (written != GmrStatus::Ok) [[unlikely]] return written;
  chain.clean();
  VmwSvgaRegisterFile::Locked locked(registers_);
  locked.write(reg::kRegGmrId, id);
  locked.write(reg::kRegGmrDescriptor, static_cast<uint32_t>(first_ppn));
  return GmrStatus::Ok;
}

GmrStatus VmwSvgaGmrs::define(ArrayView<const uint64_t> ppns, uint32_t* id) {
  kernel::ScopedMutex guard(mutex_);
  if (kind_ == GmrKind::None) [[unlikely]] return GmrStatus::NotStarted;
  if (ppns.empty()) [[unlikely]] return GmrStatus::Empty;
  if (ppns.size() > page_budget_ || page_budget_ - pages_used_ < ppns.size()) [[unlikely]] return GmrStatus::OverBudget;
  const Optional<uint32_t> fresh = ids_.allocate();
  if (!fresh.has_value()) [[unlikely]] return GmrStatus::NoId;
  const uint32_t gmr = fresh.value();
  const uint32_t count = static_cast<uint32_t>(ppns.size());
  GmrStatus status;
  if (kind_ == GmrKind::Version1) {
    status = define_v1_locked(gmr, ppns);
  } else {
    uint8_t buffer[16];
    const uint32_t body[2] = {gmr, count};
    status = send_locked(command(ByteView(buffer, sizeof(buffer)), cmd::kDefineGmr2, ArrayView<const uint32_t>(body, 2)));
    if (status == GmrStatus::Ok) {
      status = remap_locked(gmr, 0, ppns);
      if (status != GmrStatus::Ok) [[unlikely]] {
        // Take the half-filled region down again (best effort: if the sink failed, the destroy cannot be written either).
        const uint32_t undo[2] = {gmr, 0};
        (void)send_locked(command(ByteView(buffer, sizeof(buffer)), cmd::kDefineGmr2, ArrayView<const uint32_t>(undo, 2)));
      }
    }
  }
  if (status != GmrStatus::Ok) [[unlikely]] {
    (void)ids_.release(gmr);
    return status;
  }
  slots_[gmr] = count;
  pages_used_ += count;
  *id = gmr;
  return GmrStatus::Ok;
}

GmrStatus VmwSvgaGmrs::remap(uint32_t id, uint32_t first_page, ArrayView<const uint64_t> ppns) {
  kernel::ScopedMutex guard(mutex_);
  if (kind_ == GmrKind::None) [[unlikely]] return GmrStatus::NotStarted;
  if (kind_ != GmrKind::Gmr2) [[unlikely]] return GmrStatus::Unsupported;
  if (!ids_.allocated(id)) [[unlikely]] return GmrStatus::UnknownId;
  if (ppns.empty()) [[unlikely]] return GmrStatus::Empty;
  if (first_page > slots_[id] || slots_[id] - first_page < ppns.size()) [[unlikely]] return GmrStatus::OutOfRange;
  return remap_locked(id, first_page, ppns);
}

GmrStatus VmwSvgaGmrs::fill(uint32_t id, uint32_t first_page, uint32_t count, uint64_t ppn) {
  kernel::ScopedMutex guard(mutex_);
  if (kind_ == GmrKind::None) [[unlikely]] return GmrStatus::NotStarted;
  if (kind_ != GmrKind::Gmr2) [[unlikely]] return GmrStatus::Unsupported;
  if (!ids_.allocated(id)) [[unlikely]] return GmrStatus::UnknownId;
  if (count == 0) [[unlikely]] return GmrStatus::Empty;
  if (first_page > slots_[id] || slots_[id] - first_page < count) [[unlikely]] return GmrStatus::OutOfRange;
  const bool wide = (ppn >> 32) != 0;
  const uint32_t body[6] = {id, kRemapGmr2SinglePpn | (wide ? kRemapGmr2Ppn64 : kRemapGmr2Ppn32), first_page, count, static_cast<uint32_t>(ppn),
                            static_cast<uint32_t>(ppn >> 32)};
  uint8_t buffer[32];
  return send_locked(command(ByteView(buffer, sizeof(buffer)), cmd::kRemapGmr2, ArrayView<const uint32_t>(body, wide ? 6u : 5u)));
}

GmrStatus VmwSvgaGmrs::destroy(uint32_t id, uint64_t* fence) {
  uint64_t done = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    if (kind_ == GmrKind::None) [[unlikely]] return GmrStatus::NotStarted;
    if (!ids_.allocated(id)) [[unlikely]] return GmrStatus::UnknownId;
    if (kind_ == GmrKind::Gmr2) {
      uint8_t buffer[16];
      const uint32_t body[2] = {id, 0};
      const GmrStatus sent = send_locked(command(ByteView(buffer, sizeof(buffer)), cmd::kDefineGmr2, ArrayView<const uint32_t>(body, 2)));
      if (sent != GmrStatus::Ok) [[unlikely]] return sent;
      // The id may be defined again at once: a later DEFINE_GMR2 follows the destroy in the stream.
      pages_used_ -= slots_[id];
      slots_[id] = 0;
      (void)ids_.release(id);
      const GmrStatus fenced = emit_fence(&done);
      if (fence) *fence = done;
      return fenced;
    }
  }
  // Version 1: everything already sent may still point into the region; let it finish first (outside the lock: the wait is long).
  if (fences_ != nullptr) {
    const GmrStatus fenced = emit_fence(&done);
    if (fenced != GmrStatus::Ok) [[unlikely]] return fenced;
    if (fences_->wait(done) != driver::FenceStatus::Done) [[unlikely]] return GmrStatus::FenceFailed;
  }
  kernel::ScopedMutex guard(mutex_);
  if (!ids_.allocated(id)) [[unlikely]] return GmrStatus::UnknownId;   // (destroyed by another thread meanwhile)
  {
    VmwSvgaRegisterFile::Locked locked(registers_);
    locked.write(reg::kRegGmrId, id);
    locked.write(reg::kRegGmrDescriptor, 0);
  }
  pages_used_ -= slots_[id];
  slots_[id] = 0;
  (void)ids_.release(id);
  if (fence) *fence = 0;
  return GmrStatus::Ok;
}

}  // namespace hardware::vmw_svga
