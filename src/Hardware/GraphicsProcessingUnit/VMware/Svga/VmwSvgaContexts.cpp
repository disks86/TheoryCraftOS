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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaContexts.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr uint32_t kPageBytes = 4096;
// One command of this file: at most the 3D header and four words.
constexpr uint64_t kCommandBytes = 8 + 16;
static_assert(layout::SVGA3dCmdDXSetCOTable::kBytes == 16 && layout::SVGA3dCmdDXReadbackCOTable::kBytes == 8 &&
              layout::SVGA3dCmdDXGrowCOTable::kBytes == 16 && layout::SVGA3dCmdDXBindContext::kBytes == 12 &&
              layout::SVGA3dCmdBindGBContext::kBytes == 12);
static_assert(layout::SVGAGBContextData::kBytes == kGbContextBytes && layout::SVGADXContextMobFormat::kBytes == kDxContextBytes);
static_assert(kCotableUnbindOrder[kCotableTypes - 1] == def::kCotableUaview, "UAVIEW is last, so an 11-table context stops before it");

constexpr uint32_t page_round(uint64_t bytes) { return static_cast<uint32_t>((bytes + kPageBytes - 1) / kPageBytes * kPageBytes); }

ContextStatus from_mob(MobLifeStatus status) {
  switch (status) {
    case MobLifeStatus::Ok: return ContextStatus::Ok;
    case MobLifeStatus::NoMemory: return ContextStatus::NoMemory;
    case MobLifeStatus::TooLarge: return ContextStatus::TooLarge;
    case MobLifeStatus::NoId: return ContextStatus::NoId;
    case MobLifeStatus::FenceFailed: return ContextStatus::FenceFailed;
    default: return ContextStatus::SinkFailed;
  }
}
}  // namespace

const char* context_status_name(ContextStatus status) {
  switch (status) {
    case ContextStatus::Ok: return "ok";
    case ContextStatus::NotStarted: return "contexts not available";
    case ContextStatus::Unsupported: return "COTable type needs a higher shader model";
    case ContextStatus::NoId: return "no free context id";
    case ContextStatus::NoMemory: return "out of memory";
    case ContextStatus::TooLarge: return "COTable id too large";
    case ContextStatus::NotLive: return "not a live context";
    case ContextStatus::NotBound: return "context not bound";
    case ContextStatus::SinkFailed: return "context command could not be written";
    case ContextStatus::FenceFailed: return "context fence failed";
  }
  return "unknown";
}

uint32_t cotable_initial_bytes(uint32_t type) {
  if (type >= kCotableTypes) [[unlikely]] return 0;
  const uint32_t entry = kCotableEntryBytes[type];
  uint32_t entries = kPageBytes / entry;
  entries += type == def::kCotableElementlayout || type == def::kCotableBlendstate;   // (Linux: two pages for these)
  entries = entries == 0 ? 1 : entries;                                                // (stream output: 2048-byte entries, two per page)
  return page_round(uint64_t{entries} * entry);
}

bool write_context_define(VmwSvgaCommandWriter& writer, ContextKind kind, uint32_t cid) {
  const uint32_t body[1] = {cid};
  const uint32_t id = kind == ContextKind::Legacy ? cmd::k3dContextDefine
                                                  : (kind == ContextKind::GuestBacked ? cmd::k3dDefineGbContext : cmd::k3dDxDefineContext);
  return writer.command_3d(id, ArrayView<const uint32_t>(body, 1));
}

bool write_context_destroy(VmwSvgaCommandWriter& writer, ContextKind kind, uint32_t cid) {
  const uint32_t body[1] = {cid};
  const uint32_t id = kind == ContextKind::Legacy ? cmd::k3dContextDestroy
                                                  : (kind == ContextKind::GuestBacked ? cmd::k3dDestroyGbContext : cmd::k3dDxDestroyContext);
  return writer.command_3d(id, ArrayView<const uint32_t>(body, 1));
}

bool write_bind_context(VmwSvgaCommandWriter& writer, ContextKind kind, uint32_t cid, uint32_t mob_id, bool valid_contents) {
  if (kind == ContextKind::Legacy) [[unlikely]] return false;
  const uint32_t body[3] = {cid, mob_id, valid_contents ? 1u : 0u};
  return writer.command_3d(kind == ContextKind::GuestBacked ? cmd::k3dBindGbContext : cmd::k3dDxBindContext, ArrayView<const uint32_t>(body, 3));
}

bool write_readback_context(VmwSvgaCommandWriter& writer, ContextKind kind, uint32_t cid) {
  if (kind == ContextKind::Legacy) [[unlikely]] return false;
  const uint32_t body[1] = {cid};
  return writer.command_3d(kind == ContextKind::GuestBacked ? cmd::k3dReadbackGbContext : cmd::k3dDxReadbackContext,
                           ArrayView<const uint32_t>(body, 1));
}

bool write_dx_set_cotable(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t mob_id, uint32_t type, uint32_t valid_bytes) {
  if (type >= kCotableTypes) [[unlikely]] return false;
  const uint32_t body[4] = {cid, mob_id, type, valid_bytes};
  return writer.command_3d(cmd::k3dDxSetCotable, ArrayView<const uint32_t>(body, 4));
}

bool write_dx_readback_cotable(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t type) {
  if (type >= kCotableTypes) [[unlikely]] return false;
  const uint32_t body[2] = {cid, type};
  return writer.command_3d(cmd::k3dDxReadbackCotable, ArrayView<const uint32_t>(body, 2));
}

bool write_dx_grow_cotable(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t mob_id, uint32_t type, uint32_t valid_bytes) {
  if (type >= kCotableTypes || mob_id == def::kInvalidId) [[unlikely]] return false;
  const uint32_t body[4] = {cid, mob_id, type, valid_bytes};
  return writer.command_3d(cmd::k3dDxGrowCotable, ArrayView<const uint32_t>(body, 4));
}

// ---- the manager ----

ContextStatus VmwSvgaContexts::start(const VmwSvgaDeviceInfo& info, bool three_d, bool command_buffers) {
  kernel::ScopedMutex guard(mutex_);
  const bool mobs = mobs_ != nullptr && info.mobs_usable && mobs_->otables_set();
  const uint32_t gb_entries = mobs ? mobs_->otable_entries(def::kOtableContext) : 0;
  const uint32_t dx_entries = mobs ? mobs_->otable_entries(def::kOtableDxcontext) : 0;
  legacy_ = three_d && info.has(reg::kCap3d);
  gb_ = three_d && gb_entries != 0;
  dx_ok_ = three_d && dx_entries != 0 && info.shader_model != ShaderModel::None && info.has(reg::kCapDx) && command_buffers && dx_ != nullptr;
  if (!legacy_ && !gb_ && !dx_ok_) [[unlikely]] {
    started_ = false;
    return ContextStatus::NotStarted;
  }
  model_ = info.shader_model;
  grow_ = info.has2(reg::kCap2GrowOtable);
  if (!started_) {
    uint32_t limit = kMaxContexts;
    limit = legacy_ && reg::kHbMaxContextIds < limit ? reg::kHbMaxContextIds : limit;
    limit = gb_ && gb_entries < limit ? gb_entries : limit;
    limit = dx_ok_ && dx_entries < limit ? dx_entries : limit;
    ids_.reset(limit);
  }
  started_ = true;
  return ContextStatus::Ok;
}

void VmwSvgaContexts::forget_all() {
  kernel::ScopedMutex guard(mutex_);
  contexts_.clear();   // (the MOBs went with the MOB manager's release_all())
  ids_.reset(0);
  started_ = false;
}

bool VmwSvgaContexts::has(ContextKind kind) const {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return false;
  return kind == ContextKind::Legacy ? legacy_ : (kind == ContextKind::GuestBacked ? gb_ : dx_ok_);
}

bool VmwSvgaContexts::live(const VmwSvgaContext* context) const {
  kernel::ScopedMutex guard(mutex_);
  return live_locked(context);
}

bool VmwSvgaContexts::cotable_id_taken(const VmwSvgaContext* context, uint32_t type, uint32_t id) const {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(context) || context->kind != ContextKind::Dx || type >= context->cotable_count) [[unlikely]] return false;
  return context->ids->pools[type].allocated(id);
}

uint32_t VmwSvgaContexts::cotable_id_limit(const VmwSvgaContext* context, uint32_t type) const {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(context) || context->kind != ContextKind::Dx || type >= context->cotable_count) [[unlikely]] return 0;
  return context->ids->pools[type].limit();
}

uint32_t VmwSvgaContexts::count() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(contexts_.count());
}

uint32_t VmwSvgaContexts::count(ContextKind kind) const {
  kernel::ScopedMutex guard(mutex_);
  uint32_t n = 0;
  for (const VmwSvgaContext& c : contexts_) n += c.kind == kind;
  return n;
}

ContextStatus VmwSvgaContexts::send_locked(ConstByteView commands) {
  if (commands.empty() || !sink_.submit_commands(commands)) [[unlikely]] return ContextStatus::SinkFailed;
  return ContextStatus::Ok;
}

ContextStatus VmwSvgaContexts::wait_locked() {
  uint64_t fence = 0;
  if (fences_.emit(&fence) != FenceEmitStatus::Ok || fences_.wait(fence) != driver::FenceStatus::Done) [[unlikely]] return ContextStatus::FenceFailed;
  return ContextStatus::Ok;
}

void VmwSvgaContexts::free_mobs_locked(VmwSvgaContext& context) {
  for (VmwSvgaCotable& table : context.cotables) {
    if (table.mob != nullptr) (void)mobs_->destroy(table.mob);
    table.mob = nullptr;
    table.bound = false;
  }
  if (context.backing != nullptr) (void)mobs_->destroy(context.backing);
  context.backing = nullptr;
}

ContextStatus VmwSvgaContexts::create_cotables_locked(VmwSvgaContext& context) {
  context.cotable_count = model_ == ShaderModel::Sm50 ? kCotableTypes : def::kCotableDx10Max;
  context.ids = UniquePointer<VmwSvgaCotableIds>::make(allocator_);
  if (!context.ids) [[unlikely]] return ContextStatus::NoMemory;
  for (uint32_t type = 0; type < context.cotable_count; ++type) context.ids->pools[type].reset(def::kCotableMaxIds);
  for (uint32_t type = 0; type < context.cotable_count; ++type) {
    VmwSvgaCotable& table = context.cotables[type];
    table.type = static_cast<uint8_t>(type);
    table.bytes = cotable_initial_bytes(type);
    table.valid_bytes = 0;
    const MobLifeStatus made = mobs_->create(table.bytes, &table.mob);
    if (made != MobLifeStatus::Ok) [[unlikely]] return from_mob(made);
  }
  return ContextStatus::Ok;
}

ContextStatus VmwSvgaContexts::bind_cotables_locked(VmwSvgaContext& context) {
  uint8_t buffer[kCotableTypes * kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  for (uint32_t type = 0; type < context.cotable_count; ++type) {
    const VmwSvgaCotable& table = context.cotables[type];
    if (table.valid_bytes != 0) driver::dma_clean(table.mob->view().first(table.bytes));
    if (!write_dx_set_cotable(writer, context.cid, table.mob->id, type, table.valid_bytes)) [[unlikely]] return ContextStatus::SinkFailed;
  }
  const ContextStatus sent = send_locked(writer.written());
  if (sent != ContextStatus::Ok) [[unlikely]] return sent;
  for (uint32_t type = 0; type < context.cotable_count; ++type) context.cotables[type].bound = true;
  return ContextStatus::Ok;
}

ContextStatus VmwSvgaContexts::create(ContextKind kind, VmwSvgaContext** out) {
  *out = nullptr;
  kernel::ScopedMutex guard(mutex_);
  const bool available = started_ && (kind == ContextKind::Legacy ? legacy_ : (kind == ContextKind::GuestBacked ? gb_ : dx_ok_));
  if (!available) [[unlikely]] return ContextStatus::NotStarted;
  const Optional<uint32_t> cid = ids_.allocate();
  if (!cid.has_value()) [[unlikely]] return ContextStatus::NoId;
  VmwSvgaContext* context = contexts_.emplace();
  if (context == nullptr) [[unlikely]] {
    (void)ids_.release(cid.value());
    return ContextStatus::NoMemory;
  }
  context->kind = kind;
  context->cid = cid.value();
  auto fail = [&](ContextStatus status, bool defined) {
    if (defined) {
      uint8_t undo[2 * kCommandBytes];
      VmwSvgaCommandWriter writer(ByteView(undo, sizeof(undo)));
      bool written = true;
      if (context->bound) written = write_bind_context(writer, kind, context->cid, def::kInvalidId, false);
      if (written && write_context_destroy(writer, kind, context->cid)) (void)send_locked(writer.written());
    }
    if (kind != ContextKind::Legacy) free_mobs_locked(*context);
    (void)ids_.release(context->cid);
    (void)contexts_.erase(context);
    return status;
  };
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter define(ByteView(buffer, sizeof(buffer)));
  if (!write_context_define(define, kind, context->cid)) [[unlikely]] return fail(ContextStatus::SinkFailed, false);
  const ContextStatus defined = send_locked(define.written());
  if (defined != ContextStatus::Ok) [[unlikely]] return fail(defined, false);
  if (kind == ContextKind::Legacy) {
    *out = context;
    return ContextStatus::Ok;
  }
  const MobLifeStatus made = mobs_->create(kind == ContextKind::GuestBacked ? kGbContextBytes : kDxContextBytes, &context->backing);
  if (made != MobLifeStatus::Ok) [[unlikely]] return fail(from_mob(made), true);
  if (kind == ContextKind::Dx) {
    // (before the bind, so that a failed allocation sends nothing more)
    const ContextStatus tables = create_cotables_locked(*context);
    if (tables != ContextStatus::Ok) [[unlikely]] return fail(tables, true);
  }
  VmwSvgaCommandWriter bind(ByteView(buffer, sizeof(buffer)));
  if (!write_bind_context(bind, kind, context->cid, context->backing->id, false)) [[unlikely]] return fail(ContextStatus::SinkFailed, true);
  const ContextStatus bound = send_locked(bind.written());
  if (bound != ContextStatus::Ok) [[unlikely]] return fail(bound, true);
  context->bound = true;
  if (kind == ContextKind::Dx) {
    const ContextStatus tables = bind_cotables_locked(*context);
    if (tables != ContextStatus::Ok) [[unlikely]] return fail(tables, true);
  }
  *out = context;
  return ContextStatus::Ok;
}

ContextStatus VmwSvgaContexts::unbind_cotables_locked(VmwSvgaContext& context, bool keep_contents) {
  uint8_t buffer[2 * kCotableTypes * kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  for (uint32_t type : kCotableUnbindOrder) {
    if (type >= context.cotable_count || !context.cotables[type].bound) continue;
    bool written = !keep_contents || write_dx_readback_cotable(writer, context.cid, type);
    written = written && write_dx_set_cotable(writer, context.cid, def::kInvalidId, type, 0);
    if (!written) [[unlikely]] return ContextStatus::SinkFailed;
  }
  if (writer.size() == 0) return ContextStatus::Ok;
  const ContextStatus sent = send_locked(writer.written());
  if (sent != ContextStatus::Ok) [[unlikely]] return sent;
  for (uint32_t type = 0; type < context.cotable_count; ++type) {
    VmwSvgaCotable& table = context.cotables[type];
    if (!table.bound) continue;
    table.bound = false;
    table.valid_bytes = keep_contents ? table.bytes : 0;   // (the readback writes the whole table)
  }
  return ContextStatus::Ok;
}

ContextStatus VmwSvgaContexts::unbind(VmwSvgaContext* context, bool keep_contents) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(context)) [[unlikely]] return ContextStatus::NotLive;
  if (context->kind == ContextKind::Legacy || !context->bound) [[unlikely]] return ContextStatus::NotBound;
  if (context->kind == ContextKind::Dx) {
    const ContextStatus tables = unbind_cotables_locked(*context, keep_contents);
    if (tables != ContextStatus::Ok) [[unlikely]] return tables;
  }
  uint8_t buffer[2 * kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  bool written = !keep_contents || write_readback_context(writer, context->kind, context->cid);
  written = written && write_bind_context(writer, context->kind, context->cid, def::kInvalidId, false);
  if (!written) [[unlikely]] return ContextStatus::SinkFailed;
  const ContextStatus sent = send_locked(writer.written());
  if (sent != ContextStatus::Ok) [[unlikely]] return sent;
  context->bound = false;
  context->valid_contents = false;
  if (!keep_contents) return ContextStatus::Ok;
  const ContextStatus waited = wait_locked();
  if (waited != ContextStatus::Ok) [[unlikely]] return waited;   // (unbound, but the read-back state is not known to be there)
  context->valid_contents = true;
  driver::dma_invalidate(context->backing->view().first(context->kind == ContextKind::GuestBacked ? kGbContextBytes : kDxContextBytes));
  for (uint32_t type = 0; type < context->cotable_count; ++type)
    driver::dma_invalidate(context->cotables[type].mob->view().first(context->cotables[type].bytes));
  return ContextStatus::Ok;
}

ContextStatus VmwSvgaContexts::rebind(VmwSvgaContext* context) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(context)) [[unlikely]] return ContextStatus::NotLive;
  if (context->kind == ContextKind::Legacy) [[unlikely]] return ContextStatus::NotBound;
  if (context->bound) return ContextStatus::Ok;
  if (context->valid_contents)
    driver::dma_clean(context->backing->view().first(context->kind == ContextKind::GuestBacked ? kGbContextBytes : kDxContextBytes));
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_bind_context(writer, context->kind, context->cid, context->backing->id, context->valid_contents)) [[unlikely]]
    return ContextStatus::SinkFailed;
  const ContextStatus sent = send_locked(writer.written());
  if (sent != ContextStatus::Ok) [[unlikely]] return sent;
  context->bound = true;
  if (context->kind == ContextKind::Dx) return bind_cotables_locked(*context);
  return ContextStatus::Ok;
}

ContextStatus VmwSvgaContexts::destroy(VmwSvgaContext* context) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(context)) [[unlikely]] return ContextStatus::NotLive;
  return destroy_locked(context);
}

bool VmwSvgaContexts::destroy_all() {
  kernel::ScopedMutex guard(mutex_);
  bool clean = true;
  while (contexts_.count() != 0) {
    VmwSvgaContext* first = nullptr;
    for (VmwSvgaContext& c : contexts_) {
      first = &c;
      break;
    }
    if (destroy_locked(first) != ContextStatus::Ok) [[unlikely]] {
      // (the device is going down: what could not be sent is forgotten; its MOBs go with the MOB take-down)
      clean = false;
      (void)ids_.release(first->cid);
      (void)contexts_.erase(first);
    }
  }
  return clean;
}

ContextStatus VmwSvgaContexts::destroy_locked(VmwSvgaContext* context) {
  if (context->kind == ContextKind::Dx && context->bound) {
    const ContextStatus tables = unbind_cotables_locked(*context, false);
    if (tables != ContextStatus::Ok) [[unlikely]] return tables;
  }
  uint8_t buffer[2 * kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  bool written = true;
  if (context->kind != ContextKind::Legacy && context->bound) written = write_bind_context(writer, context->kind, context->cid, def::kInvalidId, false);
  written = written && write_context_destroy(writer, context->kind, context->cid);
  if (!written) [[unlikely]] return ContextStatus::SinkFailed;
  const ContextStatus sent = send_locked(writer.written());
  if (sent != ContextStatus::Ok) [[unlikely]] return sent;
  // The MOBs after the context: their destroys follow in the stream, their memory waits for the fence.
  if (context->kind != ContextKind::Legacy) free_mobs_locked(*context);
  (void)ids_.release(context->cid);   // (a later define of this id follows the destroy in the stream)
  (void)contexts_.erase(context);
  return ContextStatus::Ok;
}

ContextStatus VmwSvgaContexts::ensure_cotable(VmwSvgaContext* context, uint32_t type, uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(context) || context->kind != ContextKind::Dx) [[unlikely]] return ContextStatus::NotLive;
  return ensure_locked(*context, type, id);
}

ContextStatus VmwSvgaContexts::allocate_cotable_id(VmwSvgaContext* context, uint32_t type, uint32_t* id) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(context) || context->kind != ContextKind::Dx) [[unlikely]] return ContextStatus::NotLive;
  if (type >= context->cotable_count) [[unlikely]] return ContextStatus::Unsupported;
  const Optional<uint32_t> taken = context->ids->pools[type].allocate();
  if (!taken.has_value()) [[unlikely]] return ContextStatus::NoId;
  const ContextStatus grown = ensure_locked(*context, type, taken.value());
  if (grown != ContextStatus::Ok) [[unlikely]] {
    (void)context->ids->pools[type].release(taken.value());
    return grown;
  }
  *id = taken.value();
  return ContextStatus::Ok;
}

ContextStatus VmwSvgaContexts::release_cotable_id(VmwSvgaContext* context, uint32_t type, uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(context) || context->kind != ContextKind::Dx) [[unlikely]] return ContextStatus::NotLive;
  if (type >= context->cotable_count || !context->ids->pools[type].release(id)) [[unlikely]] return ContextStatus::NoId;
  return ContextStatus::Ok;
}

ContextStatus VmwSvgaContexts::ensure_locked(VmwSvgaContext& owner, uint32_t type, uint32_t id) {
  VmwSvgaContext* context = &owner;
  if (type >= kCotableTypes) [[unlikely]] return ContextStatus::Unsupported;
  if (type >= context->cotable_count) [[unlikely]] return ContextStatus::Unsupported;
  if (id >= def::kCotableMaxIds) [[unlikely]] return ContextStatus::TooLarge;
  if (!context->bound) [[unlikely]] return ContextStatus::NotBound;
  VmwSvgaCotable& table = context->cotables[type];
  if (id < table.entries()) return ContextStatus::Ok;
  const uint32_t entry = kCotableEntryBytes[type];
  const uint32_t limit = page_round(uint64_t{def::kCotableMaxIds} * entry);   // (at most 65533 * 2048 bytes: fits 32 bits)
  uint64_t bytes = table.bytes;
  while (bytes / entry <= id) bytes *= 2;   // (Linux doubles; bytes starts at a page and id < 65533, so this ends)
  const uint32_t new_bytes = bytes > limit ? limit : static_cast<uint32_t>(bytes);
  // Step 3: the device's contents into the old MOB, waited for.
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter readback(ByteView(buffer, sizeof(buffer)));
  if (!write_dx_readback_cotable(readback, context->cid, type)) [[unlikely]] return ContextStatus::SinkFailed;
  ContextStatus status = send_locked(readback.written());
  if (status == ContextStatus::Ok) status = wait_locked();
  if (status != ContextStatus::Ok) [[unlikely]] return status;
  const ByteView old_view = table.mob->view().first(table.bytes);
  driver::dma_invalidate(old_view);
  VmwSvgaMob* grown = nullptr;
  const MobLifeStatus made = mobs_->create(new_bytes, &grown);
  if (made != MobLifeStatus::Ok) [[unlikely]] return from_mob(made);
  // The old contents at the start, the rest zeroed (invalid entries): what DX_GROW_COTABLE requires, and what SET_COTABLE's valid size says.
  const ByteView new_view = grown->view().first(new_bytes);
  if (!new_view.first(table.bytes).copy_from(ConstByteView(old_view.data(), old_view.size()))) [[unlikely]] {
    (void)mobs_->destroy(grown);
    return ContextStatus::NoMemory;
  }
  driver::dma_clean(new_view);
  VmwSvgaCommandWriter set(ByteView(buffer, sizeof(buffer)));
  const bool written = grow_ ? write_dx_grow_cotable(set, context->cid, grown->id, type, table.bytes)
                             : write_dx_set_cotable(set, context->cid, grown->id, type, table.bytes);
  if (!written) [[unlikely]] {
    (void)mobs_->destroy(grown);
    return ContextStatus::SinkFailed;
  }
  status = send_locked(set.written());
  if (status != ContextStatus::Ok) [[unlikely]] {
    (void)mobs_->destroy(grown);   // (the old table stays bound)
    return status;
  }
  // The old MOB was valid while the command ran: its destroy follows it in the stream.
  (void)mobs_->destroy(table.mob);
  table.mob = grown;
  table.valid_bytes = table.bytes;
  table.bytes = new_bytes;
  return ContextStatus::Ok;
}

}  // namespace hardware::vmw_svga
