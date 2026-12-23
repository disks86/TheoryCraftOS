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

// Queries of a VMware SVGA device (Svga.md 11.2, 11.3; result layouts: Svga.Structures.md section 5).
//
// Pre-DX (legacy and guest-backed contexts): occlusion queries only (the D3D9 model; the other SVGA3dQueryType values are DX query types). The device
// writes an SVGA3dQueryResult {totalSize, state, result32} (12 bytes); state goes from PENDING (0) to SUCCEEDED (1) or FAILED (2). The guest writes
// {12, NEW (3), 0} before each begin, so that a result never seen is told apart from a pending one.
//   Guest-backed: BEGIN_GB_QUERY {cid, type}, END_GB_QUERY {cid, type, mob, offset}, WAIT_FOR_GB_QUERY {cid, type, mob, offset}; each query has a
//   one-page MOB of its own, the result at offset 0.
//   Host-backed: BEGIN_QUERY {cid, type}, END_QUERY / WAIT_FOR_QUERY {cid, type, SVGAGuestPtr}; the result lies where the caller says (a GMR or
//   VRAM, SVGA_GMR_FRAMEBUFFER), with its CPU view.
// One query of a type is active in a context at a time (begin while another is active: Busy).
//
// DX: DX_DEFINE_QUERY {queryId, type, flags} (flags: SVGA3D_DXQUERY_FLAG_PREDICATEHINT only), DX_BIND_QUERY {queryId, mob}, DX_SET_QUERY_OFFSET
// {queryId, 0}, DX_BEGIN_QUERY / DX_END_QUERY / DX_READBACK_QUERY / DX_DESTROY_QUERY {queryId}, all in the DX context. The id is a DXQUERY COTable
// entry (the table grown for it). The result is the 4-byte SVGA3dQueryState followed by the type's structure, set to NEW before each begin (11.3, as
// Mesa does); each query has a one-page MOB of its own (a slot of align(result + 4, 8) bytes at offset 0). TIMESTAMP has no begin (Direct3D's
// timestamp is ended only). The per-stream types (SOSTATS_STREAMn, SOP_STREAMn, 8..15) need SM 5 (multiple streams are a Direct3D 11 feature; no
// source ties them to a shader model: see the status file).
//
// result(wait): with `wait` the device is asked to write the result (WAIT_FOR_*_QUERY / DX_READBACK_QUERY) and a fence behind it is waited for.
//
// Thread-safe: one lock. Lock order: this lock, the context manager's, the MOB manager's, the fences', the sinks'.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaContexts.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vmw_svga {

enum class QueryStatus : uint8_t {
  Ok,
  NotStarted,
  BadType,       // a type the context's kind does not have (or begin of a timestamp), bad flags
  Unsupported,   // a type that needs a higher shader model
  Busy,          // another query of the type is active in the context
  NotActive,     // end without begin
  NotReady,      // the device has not written the result (state PENDING or NEW)
  Failed,        // the device wrote state FAILED
  NoId,
  NoMemory,
  TooSmall,      // the result does not fit the caller's buffer, or the host-backed location is too short
  NotLive,
  NotBound,      // the DX context is not bound
  SinkFailed,
  FenceFailed,
};
const char* query_status_name(QueryStatus status);

inline constexpr uint32_t kQueryResultBytes = 12;   // SVGA3dQueryResult
// The DX result structure of `type` (Svga.Structures.md section 5), 0 for an unknown type.
uint32_t dx_query_result_bytes(uint32_t type);
// A DX query slot: the state word and the result, rounded up to 8 bytes (Mesa's packing).
uint32_t dx_query_slot_bytes(uint32_t type);

struct QueryLocation {   // host-backed: where the device writes the SVGA3dQueryResult
  uint32_t gmr_id = 0;
  uint32_t offset = 0;
  ByteView cpu;          // the CPU view of those 12 bytes (or more)
};

// The commands, written whole or not at all.
bool write_begin_query(VmwSvgaCommandWriter& writer, bool guest_backed, uint32_t cid, uint32_t type);
bool write_end_query(VmwSvgaCommandWriter& writer, bool guest_backed, uint32_t cid, uint32_t type, uint32_t mob_or_gmr, uint32_t offset);
bool write_wait_for_query(VmwSvgaCommandWriter& writer, bool guest_backed, uint32_t cid, uint32_t type, uint32_t mob_or_gmr, uint32_t offset);
bool write_dx_define_query(VmwSvgaCommandWriter& writer, uint32_t query_id, uint32_t type, uint32_t flags);
bool write_dx_bind_query(VmwSvgaCommandWriter& writer, uint32_t query_id, uint32_t mob_id);
bool write_dx_set_query_offset(VmwSvgaCommandWriter& writer, uint32_t query_id, uint32_t offset);
// DX_BEGIN_QUERY, DX_END_QUERY, DX_READBACK_QUERY, DX_DESTROY_QUERY.
bool write_dx_query_command(VmwSvgaCommandWriter& writer, uint32_t id, uint32_t query_id);

struct VmwSvgaQuery {
  VmwSvgaContext* context = nullptr;
  uint32_t type = 0;
  uint32_t query_id = 0;      // DX: the COTable id
  uint32_t flags = 0;
  VmwSvgaMob* mob = nullptr;  // GB and DX
  QueryLocation location;     // host-backed
  bool active = false;
  bool ended = false;
  ByteView result_view() const { return mob != nullptr ? mob->view() : location.cpu; }
};

class VmwSvgaQueries {
 public:
  VmwSvgaQueries(allocators::IAllocator& allocator, IVmwSvgaCommandSink& sink, IVmwSvgaDxSink* dx, VmwSvgaFences& fences, VmwSvgaMobs* mobs,
                 VmwSvgaContexts& contexts)
      : sink_(sink), dx_(dx), fences_(fences), mobs_(mobs), contexts_(contexts), queries_(allocator) {}
  VmwSvgaQueries(const VmwSvgaQueries&) = delete;
  VmwSvgaQueries& operator=(const VmwSvgaQueries&) = delete;

  [[nodiscard]] QueryStatus start(const VmwSvgaDeviceInfo& info);
  void forget_all();

  // A guest-backed or DX query (by the context's kind).
  [[nodiscard]] QueryStatus create(VmwSvgaContext* context, uint32_t type, uint32_t flags, VmwSvgaQuery** out);
  // A host-backed query of a legacy context, its result at `location`.
  [[nodiscard]] QueryStatus create_host(VmwSvgaContext* context, uint32_t type, const QueryLocation& location, VmwSvgaQuery** out);
  [[nodiscard]] QueryStatus begin(VmwSvgaQuery* query);
  [[nodiscard]] QueryStatus end(VmwSvgaQuery* query);
  // Pre-DX: `out` receives result32 (4 bytes). DX: `out` receives the type's structure (dx_query_result_bytes() bytes).
  [[nodiscard]] QueryStatus result(VmwSvgaQuery* query, bool wait, ByteView out);
  [[nodiscard]] QueryStatus destroy(VmwSvgaQuery* query);
  [[nodiscard]] QueryStatus destroy_all_of(VmwSvgaContext* context);
  // Every query destroyed (the device's take-down): true when every destroy was sent.
  bool destroy_all();
  uint32_t live() const;

 private:
  [[nodiscard]] QueryStatus send_locked(ConstByteView commands);
  [[nodiscard]] QueryStatus send_dx_locked(uint32_t cid, ConstByteView commands);
  [[nodiscard]] QueryStatus wait_locked();
  [[nodiscard]] QueryStatus destroy_locked(VmwSvgaQuery* query);
  void reset_result_locked(VmwSvgaQuery& query);
  bool live_locked(const VmwSvgaQuery* query) const { return query != nullptr && queries_.contains(query); }

  IVmwSvgaCommandSink& sink_;
  IVmwSvgaDxSink* dx_;
  VmwSvgaFences& fences_;
  VmwSvgaMobs* mobs_;
  VmwSvgaContexts& contexts_;
  mutable kernel::Mutex mutex_;
  Hive<VmwSvgaQuery> queries_;
  ShaderModel model_ = ShaderModel::None;
  bool started_ = false;
};

}  // namespace hardware::vmw_svga
