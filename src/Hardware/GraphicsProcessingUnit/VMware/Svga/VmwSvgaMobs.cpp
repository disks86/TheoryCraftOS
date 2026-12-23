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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaMobs.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"
#include "Utility/Move.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr bool kWide = sizeof(void*) == 8;   // PT64 formats on a 64-bit kernel (9.3)
constexpr uint64_t kCommandBytes = 64;       // the largest command here: SET_OTABLE_BASE64 / GROW_OTABLE, 32 bytes

uint64_t pages_for(uint64_t bytes) { return bytes / kMobPageBytes + (bytes % kMobPageBytes != 0); }
uint64_t ppn_of(const driver::DmaBuffer& buffer) { return buffer.bus() / kMobPageBytes; }

MobLifeStatus from_mob_status(MobStatus status) {
  switch (status) {
    case MobStatus::Ok: return MobLifeStatus::Ok;
    case MobStatus::Empty: return MobLifeStatus::Empty;
    case MobStatus::TooLarge:
    case MobStatus::PpnTooLarge: return MobLifeStatus::TooLarge;
    case MobStatus::TableSpaceWrong: return MobLifeStatus::NoMemory;
  }
  return MobLifeStatus::NoMemory;
}
}  // namespace

const char* mob_life_status_name(MobLifeStatus status) {
  switch (status) {
    case MobLifeStatus::Ok: return "ok";
    case MobLifeStatus::NotStarted: return "guest-backed objects not set up";
    case MobLifeStatus::Unsupported: return "not supported by the device";
    case MobLifeStatus::AlreadySetUp: return "object tables already set up";
    case MobLifeStatus::NoId: return "no free MOB id";
    case MobLifeStatus::Empty: return "MOB without pages";
    case MobLifeStatus::TooLarge: return "MOB too large";
    case MobLifeStatus::NoMemory: return "out of memory";
    case MobLifeStatus::NotLive: return "not a live MOB";
    case MobLifeStatus::SinkFailed: return "MOB command could not be written";
    case MobLifeStatus::FenceFailed: return "MOB fence failed";
  }
  return "unknown";
}

MobLifeStatus VmwSvgaMobs::start(const VmwSvgaDeviceInfo& info) {
  kernel::ScopedMutex guard(mutex_);
  if (started_) return MobLifeStatus::Ok;
  if (!info.mobs_usable) [[unlikely]] return MobLifeStatus::NotStarted;
  plan_ = plan_otables(info);
  max_otable_depth_ = otable_max_depth(info);
  grow_ = info.has2(reg::kCap2GrowOtable);
  mob_max_bytes_ = info.mob_max_bytes;
  budget_bytes_ = info.mob_memory_bytes;
  resident_ = 0;
  live_ = retiring_ = 0;
  ids_.reset(0);
  started_ = true;
  return MobLifeStatus::Ok;
}

bool VmwSvgaMobs::otables_set() const {
  kernel::ScopedMutex guard(mutex_);
  return otables_set_;
}

MobLifeStatus VmwSvgaMobs::send_locked(ConstByteView commands) {
  if (commands.empty() || !sink_.submit_commands(commands)) [[unlikely]] return MobLifeStatus::SinkFailed;
  return MobLifeStatus::Ok;
}

MobLifeStatus VmwSvgaMobs::build_table(ArrayView<const uint64_t> ppns, uint32_t max_depth, driver::DmaBuffer& pages, MobTable& table) {
  if (ppns.empty()) [[unlikely]] return MobLifeStatus::Empty;
  if (mob_depth(ppns.size(), kWide) > max_depth) [[unlikely]] return MobLifeStatus::TooLarge;
  const uint64_t table_pages = mob_table_pages(ppns.size(), kWide);
  if (table_pages != 0 && !pages.allocate(allocator_, table_pages * kMobPageBytes, kMobPageBytes, driver::DmaZone::Anywhere)) [[unlikely]]
    return MobLifeStatus::NoMemory;
  const MobStatus built = build_mob_table_contiguous_table(ppns, pages.view(), table_pages != 0 ? ppn_of(pages) : 0, kWide, max_depth, table);
  if (built != MobStatus::Ok) [[unlikely]] {
    pages.release();
    return from_mob_status(built);
  }
  if (table_pages != 0) pages.clean();   // written before the command that names it enters the stream (9.3)
  return MobLifeStatus::Ok;
}

MobLifeStatus VmwSvgaMobs::place_otable(uint32_t type, uint64_t bytes, OTable& out) {
  if (!out.memory.allocate(allocator_, bytes, kMobPageBytes, driver::DmaZone::Anywhere)) [[unlikely]] return MobLifeStatus::NoMemory;
  const uint64_t pages = bytes / kMobPageBytes;
  const uint64_t table_pages = mob_table_pages(pages, kWide);
  if (mob_depth(pages, kWide) > max_otable_depth_) [[unlikely]] {
    out.memory.release();
    return MobLifeStatus::TooLarge;
  }
  if (table_pages != 0 && !out.table_pages.allocate(allocator_, table_pages * kMobPageBytes, kMobPageBytes, driver::DmaZone::Anywhere)) [[unlikely]] {
    out.memory.release();
    return MobLifeStatus::NoMemory;
  }
  const MobStatus built = build_mob_table_range(ppn_of(out.memory), pages, out.table_pages.view(), table_pages != 0 ? ppn_of(out.table_pages) : 0,
                                                kWide, max_otable_depth_, out.table);
  if (built != MobStatus::Ok) [[unlikely]] {
    out.memory.release();
    out.table_pages.release();
    return from_mob_status(built);
  }
  out.memory.clean();
  if (table_pages != 0) out.table_pages.clean();
  (void)type;
  return MobLifeStatus::Ok;
}

void VmwSvgaMobs::clear_otables_locked() {
  for (OTable& t : otables_) {
    t.memory.release();
    t.table_pages.release();
    t.table = MobTable{};
    t.entries = 0;
    t.set = false;
  }
  otables_set_ = false;
}

MobLifeStatus VmwSvgaMobs::setup_otables() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return MobLifeStatus::NotStarted;
  if (otables_set_) [[unlikely]] return MobLifeStatus::AlreadySetUp;
  MobLifeStatus status = MobLifeStatus::Ok;
  for (uint32_t i = 0; i < plan_.count && status == MobLifeStatus::Ok; ++i) {
    const OTableEntry& entry = plan_.tables[i];
    OTable& table = otables_[entry.type];
    status = place_otable(entry.type, entry.size_bytes, table);
    if (status != MobLifeStatus::Ok) [[unlikely]] break;
    uint8_t buffer[kCommandBytes];
    VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
    if (!write_set_otable_base64(writer, entry.type, table.table, 0)) [[unlikely]] {
      status = MobLifeStatus::TooLarge;
      break;
    }
    status = send_locked(writer.written());
    if (status != MobLifeStatus::Ok) [[unlikely]] break;
    table.entries = entry.entries;
    table.set = true;
  }
  if (status != MobLifeStatus::Ok) [[unlikely]] {
    // Take down what the device was given, then free it after a fence (best effort: a sink that failed takes nothing more).
    bool any_set = false;
    for (uint32_t i = 0; i < plan_.count; ++i) {
      const uint32_t type = plan_.tables[i].type;
      if (!otables_[type].set) continue;
      uint8_t buffer[kCommandBytes];
      VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
      any_set |= write_clear_otable(writer, type) && send_locked(writer.written()) == MobLifeStatus::Ok;
    }
    uint64_t fence = 0;
    const bool confirmed = !any_set || (fences_.emit(&fence) == FenceEmitStatus::Ok && fences_.wait(fence, kWaitUs) == driver::FenceStatus::Done);
    if (!confirmed) [[unlikely]] {
      // The device did not confirm: keep the memory until release_all() (after the device is shut down).
      for (OTable& t : otables_) t.set = false;
      return status;
    }
    clear_otables_locked();
    return status;
  }
  otables_set_ = true;
  ids_.reset(otables_[def::kOtableMob].entries);
  return MobLifeStatus::Ok;
}

MobLifeStatus VmwSvgaMobs::define_locked(VmwSvgaMob& mob) {
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_define_mob64(writer, mob.id, mob.table)) [[unlikely]] return MobLifeStatus::TooLarge;
  return send_locked(writer.written());
}

MobLifeStatus VmwSvgaMobs::create_from_pages(ArrayView<const uint64_t> ppns, VmwSvgaMob** out) {
  *out = nullptr;
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !otables_set_) [[unlikely]] return MobLifeStatus::NotStarted;
  if (ppns.empty()) [[unlikely]] return MobLifeStatus::Empty;
  const uint64_t bytes = ppns.size() * kMobPageBytes;
  if (bytes > 0xFFFFFFFFu || (mob_max_bytes_ != 0 && bytes > mob_max_bytes_) || mob_depth(ppns.size(), kWide) > 2) [[unlikely]]
    return MobLifeStatus::TooLarge;
  uint32_t freed = 0;
  reclaim_locked(&freed);   // (a recently freed id and its memory come back first)
  const Optional<uint32_t> id = ids_.allocate();
  if (!id.has_value()) [[unlikely]] return MobLifeStatus::NoId;
  VmwSvgaMob* mob = mobs_.emplace();
  if (mob == nullptr) [[unlikely]] {
    (void)ids_.release(id.value());
    return MobLifeStatus::NoMemory;
  }
  mob->id = id.value();
  MobLifeStatus status = build_table(ppns, 2, mob->table_pages, mob->table);
  if (status == MobLifeStatus::Ok) status = define_locked(*mob);
  if (status != MobLifeStatus::Ok) [[unlikely]] {
    (void)ids_.release(mob->id);
    (void)mobs_.erase(mob);
    return status;
  }
  resident_ += bytes;
  ++live_;
  *out = mob;
  return MobLifeStatus::Ok;
}

MobLifeStatus VmwSvgaMobs::create(uint64_t bytes, VmwSvgaMob** out) {
  *out = nullptr;
  if (bytes == 0) [[unlikely]] return MobLifeStatus::Empty;
  const uint64_t pages = pages_for(bytes);
  if (pages > 0xFFFFFFFFu / kMobPageBytes) [[unlikely]] return MobLifeStatus::TooLarge;
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !otables_set_) [[unlikely]] return MobLifeStatus::NotStarted;
  const uint64_t size = pages * kMobPageBytes;
  if ((mob_max_bytes_ != 0 && size > mob_max_bytes_) || mob_depth(pages, kWide) > 2) [[unlikely]] return MobLifeStatus::TooLarge;
  uint32_t freed = 0;
  reclaim_locked(&freed);
  const Optional<uint32_t> id = ids_.allocate();
  if (!id.has_value()) [[unlikely]] return MobLifeStatus::NoId;
  VmwSvgaMob* mob = mobs_.emplace();
  if (mob == nullptr) [[unlikely]] {
    (void)ids_.release(id.value());
    return MobLifeStatus::NoMemory;
  }
  mob->id = id.value();
  MobLifeStatus status = MobLifeStatus::Ok;
  if (!mob->data.allocate(allocator_, size, kMobPageBytes, driver::DmaZone::Anywhere)) [[unlikely]] status = MobLifeStatus::NoMemory;
  if (status == MobLifeStatus::Ok) {
    mob->data.clean();   // (zeroed by the allocation; the device reads memory, not the CPU's caches)
    const uint64_t table_pages = mob_table_pages(pages, kWide);
    if (table_pages != 0 && !mob->table_pages.allocate(allocator_, table_pages * kMobPageBytes, kMobPageBytes, driver::DmaZone::Anywhere)) [[unlikely]]
      status = MobLifeStatus::NoMemory;
    if (status == MobLifeStatus::Ok) {
      const MobStatus built = build_mob_table_range(ppn_of(mob->data), pages, mob->table_pages.view(),
                                                    table_pages != 0 ? ppn_of(mob->table_pages) : 0, kWide, 2, mob->table);
      status = from_mob_status(built);
      if (status == MobLifeStatus::Ok && table_pages != 0) mob->table_pages.clean();
    }
  }
  if (status == MobLifeStatus::Ok) status = define_locked(*mob);
  if (status != MobLifeStatus::Ok) [[unlikely]] {
    (void)ids_.release(mob->id);
    (void)mobs_.erase(mob);   // (nothing reached the device: the define is the last step)
    return status;
  }
  resident_ += size;
  ++live_;
  *out = mob;
  return MobLifeStatus::Ok;
}

MobLifeStatus VmwSvgaMobs::destroy(VmwSvgaMob* mob, uint64_t* fence) {
  kernel::ScopedMutex guard(mutex_);
  if (mob == nullptr || !mobs_.contains(mob) || mob->retiring) [[unlikely]] return MobLifeStatus::NotLive;
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_destroy_mob(writer, mob->id)) [[unlikely]] return MobLifeStatus::SinkFailed;
  const MobLifeStatus sent = send_locked(writer.written());
  if (sent != MobLifeStatus::Ok) [[unlikely]] return sent;
  // From here the MOB is gone for the device (once the command runs); its memory waits for the fence.
  mob->retiring = true;
  --live_;
  ++retiring_;
  resident_ -= mob->table.size_bytes;
  uint64_t done = 0;
  const bool emitted = fences_.emit(&done) == FenceEmitStatus::Ok;
  // Without a fence nothing proves the destroy ran: the memory stays until release_all() (after shutdown), as for a lost device.
  mob->fence = emitted ? done : ~uint64_t{0};
  if (fence) *fence = mob->fence;
  return emitted ? MobLifeStatus::Ok : MobLifeStatus::FenceFailed;
}

void VmwSvgaMobs::reclaim_locked(uint32_t* freed) {
  if (retiring_ == 0) return;
  fences_.update();
  ObjectCursor cursor;
  for (bool more = mobs_.first(&cursor); more;) {
    VmwSvgaMob* mob = mobs_.element(cursor);
    if (mob->retiring && mob->fence != ~uint64_t{0} && fences_.finished(mob->fence)) {
      (void)ids_.release(mob->id);
      --retiring_;
      ++*freed;
      more = mobs_.erase(&cursor);   // (frees the page table and owned pages)
    } else {
      more = mobs_.next(&cursor);
    }
  }
}

uint32_t VmwSvgaMobs::reclaim() {
  kernel::ScopedMutex guard(mutex_);
  uint32_t freed = 0;
  reclaim_locked(&freed);
  return freed;
}

MobLifeStatus VmwSvgaMobs::take_down() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return MobLifeStatus::Ok;
  MobLifeStatus status = MobLifeStatus::Ok;
  // Every live MOB first: its OTable entry must still be there when its destroy runs.
  for (VmwSvgaMob& mob : mobs_) {
    if (mob.retiring) continue;
    uint8_t buffer[kCommandBytes];
    VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
    const MobLifeStatus sent = write_destroy_mob(writer, mob.id) ? send_locked(writer.written()) : MobLifeStatus::SinkFailed;
    if (sent != MobLifeStatus::Ok) [[unlikely]] {
      status = sent;
      continue;
    }
    mob.retiring = true;
    mob.fence = ~uint64_t{0};   // (the fence below covers it)
    --live_;
    ++retiring_;
    resident_ -= mob.table.size_bytes;
  }
  if (otables_set_) {
    for (uint32_t i = 0; i < plan_.count; ++i) {
      const uint32_t type = plan_.tables[i].type;
      if (!otables_[type].set) continue;
      uint8_t buffer[kCommandBytes];
      VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
      const MobLifeStatus sent = write_clear_otable(writer, type) ? send_locked(writer.written()) : MobLifeStatus::SinkFailed;
      if (sent != MobLifeStatus::Ok) [[unlikely]] status = sent;
      otables_[type].set = false;
    }
  }
  if (status != MobLifeStatus::Ok) [[unlikely]] return status;   // (memory kept until release_all())
  uint64_t fence = 0;
  if (fences_.emit(&fence) != FenceEmitStatus::Ok || fences_.wait(fence, kWaitUs) != driver::FenceStatus::Done) [[unlikely]]
    return MobLifeStatus::FenceFailed;
  // Everything sent before the fence has run: the MOBs and the tables are gone on the device.
  mobs_.clear();   // (frees every page table and owned page)
  retiring_ = 0;
  clear_otables_locked();
  ids_.reset(0);
  return MobLifeStatus::Ok;
}

void VmwSvgaMobs::release_all() {
  kernel::ScopedMutex guard(mutex_);
  mobs_.clear();
  clear_otables_locked();
  ids_.reset(0);
  live_ = retiring_ = 0;
  resident_ = 0;
}

MobLifeStatus VmwSvgaMobs::grow_otable(uint32_t type, uint32_t entries) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !otables_set_ || type >= OTablePlan::kMaxTables || !otables_[type].set) [[unlikely]] return MobLifeStatus::NotStarted;
  if (!grow_) [[unlikely]] return MobLifeStatus::Unsupported;
  OTable& old = otables_[type];
  uint32_t entry_bytes = 0;
  for (uint32_t i = 0; i < plan_.count; ++i)
    if (plan_.tables[i].type == type) entry_bytes = plan_.tables[i].entry_bytes;
  if (entries <= old.entries || entry_bytes == 0) [[unlikely]] return MobLifeStatus::Unsupported;
  const uint64_t raw = uint64_t{entries} * entry_bytes;
  const uint64_t bytes = pages_for(raw) * kMobPageBytes;
  if (bytes > 0xFFFFFFFFu) [[unlikely]] return MobLifeStatus::TooLarge;
  OTable grown;
  const MobLifeStatus placed = place_otable(type, bytes, grown);
  if (placed != MobLifeStatus::Ok) [[unlikely]] return placed;
  // Step 1: the old contents at the start, the rest zero (entries the device treats as invalid). The device owns the table's contents: read them
  // as it left them.
  const uint64_t valid = old.table.size_bytes;
  old.memory.invalidate();
  grown.memory.view().first(valid).copy_from(old.memory.view().first(valid));
  grown.memory.clean();
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_grow_otable(writer, type, grown.table, static_cast<uint32_t>(valid))) [[unlikely]] return MobLifeStatus::TooLarge;
  const MobLifeStatus sent = send_locked(writer.written());
  if (sent != MobLifeStatus::Ok) [[unlikely]] return sent;   // (the device still has the old table; `grown` is freed here)
  // Step 3: the old area is freed after a fence behind the command.
  uint64_t fence = 0;
  const bool confirmed = fences_.emit(&fence) == FenceEmitStatus::Ok && fences_.wait(fence, kWaitUs) == driver::FenceStatus::Done;
  if (!confirmed) [[unlikely]] {
    // The device may have the new table or still the old one: keep both. The old one moves into a retired MOB record, freed by release_all().
    VmwSvgaMob* keep = mobs_.emplace();
    if (keep != nullptr) {
      keep->retiring = true;
      keep->fence = ~uint64_t{0};
      keep->data = util::move(old.memory);
      keep->table_pages = util::move(old.table_pages);
      keep->id = ~uint32_t{0};
      ++retiring_;
    }
    old.memory = util::move(grown.memory);
    old.table_pages = util::move(grown.table_pages);
    old.table = grown.table;
    old.entries = entries;
    return MobLifeStatus::FenceFailed;
  }
  old.memory = util::move(grown.memory);
  old.table_pages = util::move(grown.table_pages);
  old.table = grown.table;
  old.entries = entries;
  if (type == def::kOtableMob) ids_.raise_limit(entries);
  return MobLifeStatus::Ok;
}

MobTable VmwSvgaMobs::otable(uint32_t type) const {
  kernel::ScopedMutex guard(mutex_);
  return type < OTablePlan::kMaxTables && otables_[type].set ? otables_[type].table : MobTable{};
}

uint32_t VmwSvgaMobs::otable_entries(uint32_t type) const {
  kernel::ScopedMutex guard(mutex_);
  return type < OTablePlan::kMaxTables && otables_[type].set ? otables_[type].entries : 0;
}

uint32_t VmwSvgaMobs::live() const {
  kernel::ScopedMutex guard(mutex_);
  return live_;
}

uint32_t VmwSvgaMobs::retiring() const {
  kernel::ScopedMutex guard(mutex_);
  return retiring_;
}

uint32_t VmwSvgaMobs::id_limit() const {
  kernel::ScopedMutex guard(mutex_);
  return ids_.limit();
}

uint64_t VmwSvgaMobs::resident_bytes() const {
  kernel::ScopedMutex guard(mutex_);
  return resident_;
}

bool VmwSvgaMobs::over_budget() const {
  kernel::ScopedMutex guard(mutex_);
  return budget_bytes_ != 0 && resident_ > budget_bytes_;
}

}  // namespace hardware::vmw_svga
