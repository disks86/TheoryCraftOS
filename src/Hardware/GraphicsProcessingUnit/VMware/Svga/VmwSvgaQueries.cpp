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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaQueries.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr uint64_t kCommandBytes = 8 + 16;
constexpr uint32_t kQueryMobBytes = 4096;
// Svga.Structures.md section 5, by SVGA3dQueryType.
constexpr uint32_t kResultBytes[def::kQuerytypeMax] = {4, 8, 12, 88, 4, 16, 4, 8, 16, 16, 16, 16, 4, 4, 4, 4};
static_assert(layout::SVGA3dQueryResult::kBytes == kQueryResultBytes && layout::SVGADXPipelineStatisticsQueryResult::kBytes == 88 &&
              layout::SVGADXTimestampDisjointQueryResult::kBytes == 12 && layout::SVGADXStreamOutStatisticsQueryResult::kBytes == 16 &&
              layout::SVGADXOcclusion64QueryResult::kBytes == 8);
static_assert(layout::SVGA3dCmdEndGBQuery::kBytes == 16 && layout::SVGA3dCmdEndQuery::kBytes == 16 && layout::SVGA3dCmdDXDefineQuery::kBytes == 12);

QueryStatus from_context(ContextStatus status) {
  switch (status) {
    case ContextStatus::Ok: return QueryStatus::Ok;
    case ContextStatus::NoId: return QueryStatus::NoId;
    case ContextStatus::NoMemory:
    case ContextStatus::TooLarge: return QueryStatus::NoMemory;
    case ContextStatus::NotBound: return QueryStatus::NotBound;
    case ContextStatus::FenceFailed: return QueryStatus::FenceFailed;
    case ContextStatus::NotLive: return QueryStatus::NotLive;
    case ContextStatus::Unsupported:
    case ContextStatus::NotStarted: return QueryStatus::Unsupported;
    case ContextStatus::SinkFailed: return QueryStatus::SinkFailed;
  }
  return QueryStatus::SinkFailed;
}
}  // namespace

const char* query_status_name(QueryStatus status) {
  switch (status) {
    case QueryStatus::Ok: return "ok";
    case QueryStatus::NotStarted: return "queries not available";
    case QueryStatus::BadType: return "query type not allowed here";
    case QueryStatus::Unsupported: return "query type needs a higher shader model";
    case QueryStatus::Busy: return "another query of the type is active";
    case QueryStatus::NotActive: return "query not begun";
    case QueryStatus::NotReady: return "query result not written yet";
    case QueryStatus::Failed: return "query failed on the device";
    case QueryStatus::NoId: return "no free query id";
    case QueryStatus::NoMemory: return "out of memory";
    case QueryStatus::TooSmall: return "query result buffer too small";
    case QueryStatus::NotLive: return "not a live query or context";
    case QueryStatus::NotBound: return "DX context not bound";
    case QueryStatus::SinkFailed: return "query command could not be written";
    case QueryStatus::FenceFailed: return "query fence failed";
  }
  return "unknown";
}

uint32_t dx_query_result_bytes(uint32_t type) { return type < def::kQuerytypeMax ? kResultBytes[type] : 0; }
uint32_t dx_query_slot_bytes(uint32_t type) {
  const uint32_t bytes = dx_query_result_bytes(type);
  return bytes == 0 ? 0 : (bytes + 4 + 7) & ~7u;
}

bool write_begin_query(VmwSvgaCommandWriter& writer, bool guest_backed, uint32_t cid, uint32_t type) {
  const uint32_t body[2] = {cid, type};
  return writer.command_3d(guest_backed ? cmd::k3dBeginGbQuery : cmd::k3dBeginQuery, ArrayView<const uint32_t>(body, 2));
}

bool write_end_query(VmwSvgaCommandWriter& writer, bool guest_backed, uint32_t cid, uint32_t type, uint32_t mob_or_gmr, uint32_t offset) {
  const uint32_t body[4] = {cid, type, mob_or_gmr, offset};
  return writer.command_3d(guest_backed ? cmd::k3dEndGbQuery : cmd::k3dEndQuery, ArrayView<const uint32_t>(body, 4));
}

bool write_wait_for_query(VmwSvgaCommandWriter& writer, bool guest_backed, uint32_t cid, uint32_t type, uint32_t mob_or_gmr, uint32_t offset) {
  const uint32_t body[4] = {cid, type, mob_or_gmr, offset};
  return writer.command_3d(guest_backed ? cmd::k3dWaitForGbQuery : cmd::k3dWaitForQuery, ArrayView<const uint32_t>(body, 4));
}

bool write_dx_define_query(VmwSvgaCommandWriter& writer, uint32_t query_id, uint32_t type, uint32_t flags) {
  const uint32_t body[3] = {query_id, type, flags};
  return writer.command_3d(cmd::k3dDxDefineQuery, ArrayView<const uint32_t>(body, 3));
}

bool write_dx_bind_query(VmwSvgaCommandWriter& writer, uint32_t query_id, uint32_t mob_id) {
  const uint32_t body[2] = {query_id, mob_id};
  return writer.command_3d(cmd::k3dDxBindQuery, ArrayView<const uint32_t>(body, 2));
}

bool write_dx_set_query_offset(VmwSvgaCommandWriter& writer, uint32_t query_id, uint32_t offset) {
  const uint32_t body[2] = {query_id, offset};
  return writer.command_3d(cmd::k3dDxSetQueryOffset, ArrayView<const uint32_t>(body, 2));
}

bool write_dx_query_command(VmwSvgaCommandWriter& writer, uint32_t id, uint32_t query_id) {
  if (id != cmd::k3dDxBeginQuery && id != cmd::k3dDxEndQuery && id != cmd::k3dDxReadbackQuery && id != cmd::k3dDxDestroyQuery) [[unlikely]]
    return false;
  const uint32_t body[1] = {query_id};
  return writer.command_3d(id, ArrayView<const uint32_t>(body, 1));
}

// ---- the manager ----

QueryStatus VmwSvgaQueries::start(const VmwSvgaDeviceInfo& info) {
  kernel::ScopedMutex guard(mutex_);
  if (!contexts_.has(ContextKind::Legacy) && !contexts_.has(ContextKind::GuestBacked) && !contexts_.has(ContextKind::Dx)) [[unlikely]] {
    started_ = false;
    return QueryStatus::NotStarted;
  }
  model_ = info.shader_model;
  started_ = true;
  return QueryStatus::Ok;
}

void VmwSvgaQueries::forget_all() {
  kernel::ScopedMutex guard(mutex_);
  queries_.clear();
  started_ = false;
}

uint32_t VmwSvgaQueries::live() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(queries_.count());
}

QueryStatus VmwSvgaQueries::send_locked(ConstByteView commands) {
  if (commands.empty() || !sink_.submit_commands(commands)) [[unlikely]] return QueryStatus::SinkFailed;
  return QueryStatus::Ok;
}

QueryStatus VmwSvgaQueries::send_dx_locked(uint32_t cid, ConstByteView commands) {
  if (dx_ == nullptr || commands.empty() || !dx_->submit_dx(cid, commands)) [[unlikely]] return QueryStatus::SinkFailed;
  return QueryStatus::Ok;
}

QueryStatus VmwSvgaQueries::wait_locked() {
  uint64_t fence = 0;
  if (fences_.emit(&fence) != FenceEmitStatus::Ok || fences_.wait(fence) != driver::FenceStatus::Done) [[unlikely]] return QueryStatus::FenceFailed;
  return QueryStatus::Ok;
}

void VmwSvgaQueries::reset_result_locked(VmwSvgaQuery& query) {
  const ByteView view = query.result_view();
  ByteWriter out(view);
  if (query.context->kind == ContextKind::Dx) {
    out.le32(def::kQuerystateNew);
    out.zeros(dx_query_slot_bytes(query.type) - 4);
  } else {
    out.le32(kQueryResultBytes);
    out.le32(def::kQuerystateNew);
    out.le32(0);
  }
  driver::dma_clean(out.written());
}

QueryStatus VmwSvgaQueries::create(VmwSvgaContext* context, uint32_t type, uint32_t flags, VmwSvgaQuery** out) {
  *out = nullptr;
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || mobs_ == nullptr) [[unlikely]] return QueryStatus::NotStarted;
  if (!contexts_.live(context) || context->kind == ContextKind::Legacy) [[unlikely]] return QueryStatus::NotLive;
  const bool dx = context->kind == ContextKind::Dx;
  if (dx) {
    if (type >= def::kQuerytypeMax || (flags & ~def::kDxqueryFlagPredicatehint) != 0) [[unlikely]] return QueryStatus::BadType;
    if (type >= def::kQuerytypeDx10Max && model_ != ShaderModel::Sm50) [[unlikely]] return QueryStatus::Unsupported;
  } else if (type != def::kQuerytypeOcclusion || flags != 0) [[unlikely]] {
    return QueryStatus::BadType;
  }
  uint32_t query_id = 0;
  if (dx) {
    const ContextStatus id = contexts_.allocate_cotable_id(context, def::kCotableDxquery, &query_id);
    if (id != ContextStatus::Ok) [[unlikely]] return from_context(id);
  }
  VmwSvgaQuery* query = queries_.emplace();
  auto fail = [&](QueryStatus status) {
    if (query != nullptr && query->mob != nullptr) (void)mobs_->destroy(query->mob);
    if (query != nullptr) (void)queries_.erase(query);
    if (dx) (void)contexts_.release_cotable_id(context, def::kCotableDxquery, query_id);
    return status;
  };
  if (query == nullptr) [[unlikely]] return fail(QueryStatus::NoMemory);
  query->context = context;
  query->type = type;
  query->flags = flags;
  query->query_id = query_id;
  const MobLifeStatus made = mobs_->create(kQueryMobBytes, &query->mob);
  if (made != MobLifeStatus::Ok) [[unlikely]] return fail(made == MobLifeStatus::NoId ? QueryStatus::NoId : QueryStatus::NoMemory);
  reset_result_locked(*query);
  if (dx) {
    uint8_t buffer[3 * kCommandBytes];
    VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
    const bool written = write_dx_define_query(writer, query_id, type, flags) && write_dx_bind_query(writer, query_id, query->mob->id) &&
                         write_dx_set_query_offset(writer, query_id, 0);
    if (!written) [[unlikely]] return fail(QueryStatus::SinkFailed);
    if (!context->bound) [[unlikely]] return fail(QueryStatus::NotBound);
    const QueryStatus sent = send_dx_locked(context->cid, writer.written());
    if (sent != QueryStatus::Ok) [[unlikely]] return fail(sent);
  }
  *out = query;
  return QueryStatus::Ok;
}

QueryStatus VmwSvgaQueries::create_host(VmwSvgaContext* context, uint32_t type, const QueryLocation& location, VmwSvgaQuery** out) {
  *out = nullptr;
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return QueryStatus::NotStarted;
  if (!contexts_.live(context) || context->kind != ContextKind::Legacy) [[unlikely]] return QueryStatus::NotLive;
  if (type != def::kQuerytypeOcclusion) [[unlikely]] return QueryStatus::BadType;
  if (location.cpu.size() < kQueryResultBytes) [[unlikely]] return QueryStatus::TooSmall;
  VmwSvgaQuery* query = queries_.emplace();
  if (query == nullptr) [[unlikely]] return QueryStatus::NoMemory;
  query->context = context;
  query->type = type;
  query->location = location;
  reset_result_locked(*query);
  *out = query;
  return QueryStatus::Ok;
}

QueryStatus VmwSvgaQueries::begin(VmwSvgaQuery* query) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(query)) [[unlikely]] return QueryStatus::NotLive;
  VmwSvgaContext* context = query->context;
  if (context->kind == ContextKind::Dx && query->type == def::kQuerytypeTimestamp) [[unlikely]] return QueryStatus::BadType;
  for (const VmwSvgaQuery& other : queries_)
    if (&other != query && other.active && other.context == context && other.type == query->type) [[unlikely]] return QueryStatus::Busy;
  if (query->active) [[unlikely]] return QueryStatus::Busy;
  reset_result_locked(*query);
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  QueryStatus sent;
  if (context->kind == ContextKind::Dx) {
    if (!context->bound) [[unlikely]] return QueryStatus::NotBound;
    sent = write_dx_query_command(writer, cmd::k3dDxBeginQuery, query->query_id) ? send_dx_locked(context->cid, writer.written())
                                                                                   : QueryStatus::SinkFailed;
  } else {
    sent = write_begin_query(writer, context->kind == ContextKind::GuestBacked, context->cid, query->type) ? send_locked(writer.written())
                                                                                                           : QueryStatus::SinkFailed;
  }
  if (sent != QueryStatus::Ok) [[unlikely]] return sent;
  query->active = true;
  query->ended = false;
  return QueryStatus::Ok;
}

QueryStatus VmwSvgaQueries::end(VmwSvgaQuery* query) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(query)) [[unlikely]] return QueryStatus::NotLive;
  VmwSvgaContext* context = query->context;
  const bool timestamp = context->kind == ContextKind::Dx && query->type == def::kQuerytypeTimestamp;
  if (!query->active && !timestamp) [[unlikely]] return QueryStatus::NotActive;
  if (timestamp) reset_result_locked(*query);
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  QueryStatus sent;
  if (context->kind == ContextKind::Dx) {
    if (!context->bound) [[unlikely]] return QueryStatus::NotBound;
    sent = write_dx_query_command(writer, cmd::k3dDxEndQuery, query->query_id) ? send_dx_locked(context->cid, writer.written())
                                                                                 : QueryStatus::SinkFailed;
  } else {
    const bool gb = context->kind == ContextKind::GuestBacked;
    sent = write_end_query(writer, gb, context->cid, query->type, gb ? query->mob->id : query->location.gmr_id, gb ? 0 : query->location.offset)
               ? send_locked(writer.written())
               : QueryStatus::SinkFailed;
  }
  if (sent != QueryStatus::Ok) [[unlikely]] return sent;
  query->active = false;
  query->ended = true;
  return QueryStatus::Ok;
}

QueryStatus VmwSvgaQueries::result(VmwSvgaQuery* query, bool wait, ByteView out) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(query)) [[unlikely]] return QueryStatus::NotLive;
  VmwSvgaContext* context = query->context;
  const bool dx = context->kind == ContextKind::Dx;
  const uint32_t bytes = dx ? dx_query_result_bytes(query->type) : 4;
  if (out.size() < bytes) [[unlikely]] return QueryStatus::TooSmall;
  if (!query->ended) [[unlikely]] return QueryStatus::NotActive;
  if (wait) {
    uint8_t buffer[kCommandBytes];
    VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
    QueryStatus sent;
    if (dx) {
      if (!context->bound) [[unlikely]] return QueryStatus::NotBound;
      sent = write_dx_query_command(writer, cmd::k3dDxReadbackQuery, query->query_id) ? send_dx_locked(context->cid, writer.written())
                                                                                        : QueryStatus::SinkFailed;
    } else {
      const bool gb = context->kind == ContextKind::GuestBacked;
      sent = write_wait_for_query(writer, gb, context->cid, query->type, gb ? query->mob->id : query->location.gmr_id,
                                  gb ? 0 : query->location.offset)
                 ? send_locked(writer.written())
                 : QueryStatus::SinkFailed;
    }
    if (sent == QueryStatus::Ok) sent = wait_locked();
    if (sent != QueryStatus::Ok) [[unlikely]] return sent;
  }
  const ByteView view = query->result_view();
  const uint32_t slot = dx ? 4 + bytes : kQueryResultBytes;
  driver::dma_invalidate(view.first(slot));
  ByteReader reader(ConstByteView(view.data(), slot));
  if (!dx) (void)reader.le32();   // totalSize
  const uint32_t state = reader.le32();
  if (state == def::kQuerystateFailed) [[unlikely]] return QueryStatus::Failed;
  if (state != def::kQuerystateSucceeded) return QueryStatus::NotReady;   // PENDING or NEW: polled for, not an error
  const ConstByteView value = reader.take(bytes);
  if (!reader.ok() || !out.first(bytes).copy_from(value)) [[unlikely]] return QueryStatus::TooSmall;
  return QueryStatus::Ok;
}

QueryStatus VmwSvgaQueries::destroy_locked(VmwSvgaQuery* query) {
  VmwSvgaContext* context = query->context;
  if (context->kind == ContextKind::Dx) {
    if (!context->bound) [[unlikely]] return QueryStatus::NotBound;
    uint8_t buffer[kCommandBytes];
    VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
    if (!write_dx_query_command(writer, cmd::k3dDxDestroyQuery, query->query_id)) [[unlikely]] return QueryStatus::SinkFailed;
    const QueryStatus sent = send_dx_locked(context->cid, writer.written());
    if (sent != QueryStatus::Ok) [[unlikely]] return sent;
    (void)contexts_.release_cotable_id(context, def::kCotableDxquery, query->query_id);
  } else if (query->active) {
    // A pre-DX query has no destroy command: an active one is ended first, so the device does not keep writing into a MOB that goes.
    uint8_t buffer[kCommandBytes];
    VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
    const bool gb = context->kind == ContextKind::GuestBacked;
    if (!write_end_query(writer, gb, context->cid, query->type, gb ? query->mob->id : query->location.gmr_id, gb ? 0 : query->location.offset))
        [[unlikely]]
      return QueryStatus::SinkFailed;
    const QueryStatus sent = send_locked(writer.written());
    if (sent != QueryStatus::Ok) [[unlikely]] return sent;
  }
  if (query->mob != nullptr) (void)mobs_->destroy(query->mob);   // (its destroy follows every command that names it)
  (void)queries_.erase(query);
  return QueryStatus::Ok;
}

QueryStatus VmwSvgaQueries::destroy(VmwSvgaQuery* query) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(query)) [[unlikely]] return QueryStatus::NotLive;
  return destroy_locked(query);
}

bool VmwSvgaQueries::destroy_all() {
  kernel::ScopedMutex guard(mutex_);
  bool clean = true;
  while (queries_.count() != 0) {
    VmwSvgaQuery* first = nullptr;
    for (VmwSvgaQuery& q : queries_) {
      first = &q;
      break;
    }
    if (destroy_locked(first) != QueryStatus::Ok) [[unlikely]] {
      clean = false;   // (forgotten: the MOBs go with the MOB take-down)
      (void)queries_.erase(first);
    }
  }
  return clean;
}

QueryStatus VmwSvgaQueries::destroy_all_of(VmwSvgaContext* context) {
  kernel::ScopedMutex guard(mutex_);
  for (;;) {
    VmwSvgaQuery* found = nullptr;
    for (VmwSvgaQuery& q : queries_)
      if (q.context == context) {
        found = &q;
        break;
      }
    if (found == nullptr) return QueryStatus::Ok;
    const QueryStatus status = destroy_locked(found);
    if (status != QueryStatus::Ok) [[unlikely]] return status;
  }
}

}  // namespace hardware::vmw_svga
