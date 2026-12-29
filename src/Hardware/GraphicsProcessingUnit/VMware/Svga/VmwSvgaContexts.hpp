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

// 3D contexts of a VMware SVGA device and the object tables of DX contexts (Svga.md 10.5).
//
// Context ids: one namespace for all kinds, as Linux keeps one id space for its context resources: pre-DX commands such as SET_SHADER name a cid
// without saying its kind. Below 256: SVGA3D_HB_MAX_CONTEXT_IDS, and the entries of the context and DXCONTEXT OTables (the smaller of those present).
//
// Legacy (host-backed) contexts: CONTEXT_DEFINE {cid} / CONTEXT_DESTROY {cid}. Needs SVGA_CAP_3D.
//
// Guest-backed contexts (pre-DX): DEFINE_GB_CONTEXT {cid}, a zeroed backing MOB of sizeof(SVGAGBContextData) = 16384 bytes, BIND_GB_CONTEXT {cid, mob,
// validContents}. validContents is 0 the first time and 1 only when the MOB holds state read back by READBACK_GB_CONTEXT. Eviction: READBACK (if the
// state is to be kept) then BIND {cid, SVGA3D_INVALID_ID, 0}, waited for so that the MOB holds the state. Destroy: unbind (without readback), then
// DESTROY_GB_CONTEXT, then the MOB (its destroy follows in the stream).
//
// DX contexts: the same with DX_DEFINE_CONTEXT / DX_BIND_CONTEXT / DX_READBACK_CONTEXT / DX_DESTROY_CONTEXT and an 8192-byte backing
// (SVGADXContextMobFormat) (SM 4.0 and command buffers needed: a DX context's own commands go in buffers
// with SVGA_CB_FLAG_DX_CONTEXT, IVmwSvgaDxSink). Each owns its COTables (11 types, UAVIEW as the 12th with SM 5): created with the context (one page,
// element layouts and blend states PAGE / entry + 1 entries, Linux's sizes), bound with DX_SET_COTABLE {cid, mob, type, validSizeInBytes} right after
// the context is bound. validSizeInBytes is 0 for a table never read back, else the bytes the last DX_READBACK_COTABLE wrote (the whole MOB).
// ensure_cotable() grows a table to hold an id: DX_READBACK_COTABLE and a fence, a MOB twice as large (until the id fits) holding the old contents at
// its start, then DX_GROW_COTABLE {cid, mob, type, old size} with SVGA_CAP2_GROW_OTABLE or DX_SET_COTABLE {.., old size} without; the old MOB goes
// after (its destroy follows the command in the stream, so it is still valid when the command runs). Unbinding a DX context reads back and unbinds
// the COTables in the order of 10.5 step 4 (RTVIEW, DSVIEW, SRVIEW, DXSHADER, ELEMENTLAYOUT, BLENDSTATE, DEPTHSTENCIL, RASTERIZERSTATE, SAMPLER,
// STREAMOUTPUT, DXQUERY, UAVIEW), then reads back and unbinds the context; rebinding binds the context with validContents 1 and every table again.
//
// Thread-safe: one lock around the bookkeeping and the commands of one call. Lock order: this lock, the MOB manager's, the fences', the sinks'.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandBuffers.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdPool.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaMobs.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::vmw_svga {

// Commands that run in a DX context: command buffers with SVGA_CB_FLAG_DX_CONTEXT and dxContext = cid (10.5).
class IVmwSvgaDxSink {
 public:
  [[nodiscard]] virtual bool submit_dx(uint32_t cid, ConstByteView commands) = 0;

 protected:
  constexpr IVmwSvgaDxSink() = default;
  ~IVmwSvgaDxSink() = default;
};

// The command buffers as the DX sink: context 0, SVGA_CB_FLAG_DX_CONTEXT with `cid`.
class VmwSvgaCbDxSink final : public IVmwSvgaDxSink {
 public:
  explicit VmwSvgaCbDxSink(VmwSvgaCommandBuffers& cbs) : cbs_(cbs) {}
  [[nodiscard]] bool submit_dx(uint32_t cid, ConstByteView commands) override { return cbs_.submit(0, commands, cid) == CbStatus::Ok; }

 private:
  VmwSvgaCommandBuffers& cbs_;
};

enum class ContextStatus : uint8_t {
  Ok,
  NotStarted,    // start() did not run, or the device has no such contexts (no 3D, no MOBs, no DX, no command buffers)
  Unsupported,   // a COTable type the shader model does not have (UAVIEW without SM 5)
  NoId,
  NoMemory,
  TooLarge,      // a COTable id at or above SVGA_COTABLE_MAX_IDS, or a table a MOB cannot hold
  NotLive,       // not a live context of this manager
  NotBound,      // the context's backing is not bound
  SinkFailed,
  FenceFailed,
};
const char* context_status_name(ContextStatus status);

enum class ContextKind : uint8_t { Legacy, GuestBacked, Dx };

inline constexpr uint32_t kGbContextBytes = 16384;   // sizeof(SVGAGBContextData)
inline constexpr uint32_t kDxContextBytes = 8192;    // sizeof(SVGADXContextMobFormat)
inline constexpr uint32_t kCotableTypes = def::kCotableMax;
// The entry sizes of Svga.Structures.md section 3, by COTable type.
inline constexpr uint32_t kCotableEntryBytes[kCotableTypes] = {32, 32, 32, 1024, 128, 16, 32, 64, 2048, 16, 32, 64};
// 10.5 step 4.
inline constexpr uint32_t kCotableUnbindOrder[kCotableTypes] = {
    def::kCotableRtview,          def::kCotableDsview,  def::kCotableSrview,      def::kCotableDxshader,
    def::kCotableElementlayout,   def::kCotableBlendstate, def::kCotableDepthstencil, def::kCotableRasterizerstate,
    def::kCotableSampler,         def::kCotableStreamoutput, def::kCotableDxquery,  def::kCotableUaview};
// The first size of a table of `type` (10.5 step 1): one page, PAGE / entry + 1 entries for element layouts and blend states, in whole pages.
uint32_t cotable_initial_bytes(uint32_t type);

// The commands, written whole or not at all.
bool write_context_define(VmwSvgaCommandWriter& writer, ContextKind kind, uint32_t cid);
bool write_context_destroy(VmwSvgaCommandWriter& writer, ContextKind kind, uint32_t cid);
bool write_bind_context(VmwSvgaCommandWriter& writer, ContextKind kind, uint32_t cid, uint32_t mob_id, bool valid_contents);   // GB or DX
bool write_readback_context(VmwSvgaCommandWriter& writer, ContextKind kind, uint32_t cid);
bool write_dx_set_cotable(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t mob_id, uint32_t type, uint32_t valid_bytes);
bool write_dx_readback_cotable(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t type);
bool write_dx_grow_cotable(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t mob_id, uint32_t type, uint32_t valid_bytes);

struct VmwSvgaCotable {
  VmwSvgaMob* mob = nullptr;
  uint32_t bytes = 0;         // the MOB's size (a whole number of pages)
  uint32_t valid_bytes = 0;   // read back by the last DX_READBACK_COTABLE (0: never)
  bool bound = false;
  uint8_t type = 0;           // (below kCotableTypes)
  uint32_t entries() const { return bytes / kCotableEntryBytes[type % kCotableTypes]; }
};

// The ids of one DX context's COTables (the guest chooses them, 10.5): one pool per type, below SVGA_COTABLE_MAX_IDS.
struct VmwSvgaCotableIds {
  VmwSvgaIdPool<def::kCotableMaxIds> pools[kCotableTypes];
};

struct VmwSvgaContext {
  ContextKind kind = ContextKind::Legacy;
  uint32_t cid = 0;
  VmwSvgaMob* backing = nullptr;   // GB and DX
  bool bound = false;
  bool valid_contents = false;     // the backing holds read-back state
  uint32_t cotable_count = 0;      // DX: 11, or 12 with SM 5
  VmwSvgaCotable cotables[kCotableTypes];
  UniquePointer<VmwSvgaCotableIds> ids;   // DX
};

class VmwSvgaContexts {
 public:
  static constexpr uint32_t kMaxContexts = 256;

  VmwSvgaContexts(allocators::IAllocator& allocator, IVmwSvgaCommandSink& sink, VmwSvgaFences& fences, VmwSvgaMobs* mobs, IVmwSvgaDxSink* dx)
      : allocator_(allocator), sink_(sink), fences_(fences), mobs_(mobs), dx_(dx), contexts_(allocator) {}
  VmwSvgaContexts(const VmwSvgaContexts&) = delete;
  VmwSvgaContexts& operator=(const VmwSvgaContexts&) = delete;

  // `three_d`: 7.3 decided that 3D can be offered. The kinds the device has: legacy with SVGA_CAP_3D, guest-backed with MOBs and the context OTable,
  // DX with SM 4.0, the DXCONTEXT OTable, command buffers and a DX sink. NotStarted when it has none.
  [[nodiscard]] ContextStatus start(const VmwSvgaDeviceInfo& info, bool three_d, bool command_buffers);
  void forget_all();   // (the device was reset; nothing is sent)
  bool has(ContextKind kind) const;
  ShaderModel shader_model() const { return model_; }

  // Define, and for GB / DX a zeroed backing bound with validContents 0; DX contexts get their COTables bound.
  [[nodiscard]] ContextStatus create(ContextKind kind, VmwSvgaContext** out);
  // Step 4: readback (keep_contents) and unbind; DX: the COTables first, in the order of 10.5. Waited for when the state is kept.
  [[nodiscard]] ContextStatus unbind(VmwSvgaContext* context, bool keep_contents);
  // Bind again: validContents 1 when unbind() kept the state; DX: every COTable with its read-back size.
  [[nodiscard]] ContextStatus rebind(VmwSvgaContext* context);
  // Unbind (without readback) if bound, destroy, then the MOBs.
  [[nodiscard]] ContextStatus destroy(VmwSvgaContext* context);
  // Every context destroyed (the device's take-down, 7.2 step 2, after the shaders and queries): true when every destroy was sent.
  bool destroy_all();
  // DX: the COTable of `type` holds entry `id` (grown as described above). The context must be bound.
  [[nodiscard]] ContextStatus ensure_cotable(VmwSvgaContext* context, uint32_t type, uint32_t id);
  // DX: the lowest free id of COTable `type`, the table grown to hold it; and its release (the caller destroyed the object first).
  [[nodiscard]] ContextStatus allocate_cotable_id(VmwSvgaContext* context, uint32_t type, uint32_t* id);
  [[nodiscard]] ContextStatus release_cotable_id(VmwSvgaContext* context, uint32_t type, uint32_t id);
  // DX: whether id `id` of COTable `type` is taken (false for a context that is not a live DX context, or a type it has no table of).
  bool cotable_id_taken(const VmwSvgaContext* context, uint32_t type, uint32_t id) const;
  // DX: the ids COTable `type` can hand out (0 for a context that is not a live DX context, or a type it has no table of).
  uint32_t cotable_id_limit(const VmwSvgaContext* context, uint32_t type) const;
  // Whether `context` is a live context of this manager (for the shader and query managers).
  bool live(const VmwSvgaContext* context) const;

  uint32_t count() const;
  uint32_t count(ContextKind kind) const;

 private:
  [[nodiscard]] ContextStatus send_locked(ConstByteView commands);
  [[nodiscard]] ContextStatus wait_locked();
  [[nodiscard]] ContextStatus create_cotables_locked(VmwSvgaContext& context);
  [[nodiscard]] ContextStatus bind_cotables_locked(VmwSvgaContext& context);
  [[nodiscard]] ContextStatus unbind_cotables_locked(VmwSvgaContext& context, bool keep_contents);
  [[nodiscard]] ContextStatus ensure_locked(VmwSvgaContext& context, uint32_t type, uint32_t id);
  [[nodiscard]] ContextStatus destroy_locked(VmwSvgaContext* context);
  void free_mobs_locked(VmwSvgaContext& context);
  bool live_locked(const VmwSvgaContext* context) const { return context != nullptr && contexts_.contains(context); }

  allocators::IAllocator& allocator_;
  IVmwSvgaCommandSink& sink_;
  VmwSvgaFences& fences_;
  VmwSvgaMobs* mobs_;
  IVmwSvgaDxSink* dx_;
  mutable kernel::Mutex mutex_;
  Hive<VmwSvgaContext> contexts_;
  VmwSvgaIdPool<kMaxContexts> ids_;   // one namespace for every kind (SET_SHADER and the query commands name a cid without its kind)
  ShaderModel model_ = ShaderModel::None;
  bool grow_ = false;   // SVGA_CAP2_GROW_OTABLE: DX_GROW_COTABLE
  bool legacy_ = false, gb_ = false, dx_ok_ = false;
  bool started_ = false;
};

}  // namespace hardware::vmw_svga
