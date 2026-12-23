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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Registers.hpp"

namespace hardware::intel_gen6 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint32_t kPipeControl4 = cmd::pipe_control::kHeader - 1;   // 0x7A000002: one dword shorter than the description's default
constexpr uint32_t kPipeControl5 = cmd::pipe_control::kHeader;       // 0x7A000003
static_assert(kPipeControl4 == 0x7A000002u && kPipeControl5 == 0x7A000003u, "PIPE_CONTROL headers of 11.9");
static_assert(cmd::mi_flush_dw::kHeader - 1 == mi::kFlushDw3, "MI_FLUSH_DW 3-dword form of 10.3");
static_assert(cmd::mi_batch_buffer_start::kHeader == mi::kBatchBufferStart, "MI_BATCH_BUFFER_START");
static_assert(cmd::mi_store_register_mem::kHeader == mi::kStoreRegisterMem, "MI_STORE_REGISTER_MEM");
static_assert(cmd::mi_load_register_imm::kHeader == (mi::kLoadRegisterImm | 1u), "MI_LOAD_REGISTER_IMM");
static_assert(cmd::mi_set_context::kHeader == mi::kSetContext, "MI_SET_CONTEXT");
static_assert(cmd::mi_user_interrupt::kHeader == mi::kUserInterrupt, "MI_USER_INTERRUPT");
static_assert(cmd::mi_batch_buffer_end::kHeader == mi::kBatchBufferEnd, "MI_BATCH_BUFFER_END");
static_assert(cmd::pipe_control::kPostSyncOperation.place(1) == pc::kWriteImmediate, "post-sync field");
static_assert(cmd::pipe_control::kTlbInvalidate.place(1) == pc::kTlbInvalidate, "TLB invalidate bit");
static_assert(cmd::pipe_control::kCommandStreamerStallEnable.place(1) == pc::kCsStall, "CS stall bit");
static_assert(cmd::mi_flush_dw::kStoreDataIndex.place(1) == mi::kFlushDwStoreIndex, "store index bit");
static_assert(cmd::mi_flush_dw::kVideoPipelineCacheInvalidate.place(1) == mi::kFlushDwInvalidateBsd, "BSD invalidate bit");
static_assert(cmd::mi_noop::kIdentificationNumberRegisterWriteEnable.place(1) == mi::kNoopWriteId, "MI_NOOP identification bit");
static_assert(cmd::mi_set_context::kReservedMustBe1.place(1) == ctx::kMustBeOne, "MI_SET_CONTEXT bit 8");

// The three-command preamble plus the command that needs it fail together: check the room for the whole before writing.
bool emit_all(IntelMemCommandWriter& w, const uint32_t* dwords, uint32_t count) {
  return w.emit(ArrayView<const uint32_t>(dwords, count));
}

}  // namespace

uint32_t engine_base(Engine engine) {
  constexpr uint32_t kBases[3] = {reg::kRcsBase, reg::kVcsBase, reg::kBcsBase};
  return kBases[static_cast<uint32_t>(engine) % 3u];
}

const char* engine_name(Engine engine) {
  constexpr const char* kNames[3] = {"render", "video", "blitter"};
  return kNames[static_cast<uint32_t>(engine) % 3u];
}

// ---------------------------------------------------------------- PIPE_CONTROL

const char* pipe_control_rule_name(PipeControlRule rule) {
  switch (rule) {
    case PipeControlRule::None: return "none";
    case PipeControlRule::UnknownBits: return "unknown bits";
    case PipeControlRule::AddressNotAllowed: return "post-sync address not an 8-byte aligned 32-bit GGTT address";
    case PipeControlRule::AddressWithoutPostSync: return "address or data without a post-sync operation";
    case PipeControlRule::DepthStallWithFlush: return "depth stall with a cache flush";
    case PipeControlRule::CsStallAlone: return "CS stall without a companion bit";
    case PipeControlRule::TlbWithoutPostSync: return "TLB invalidate without post-sync and CS stall";
    case PipeControlRule::FlushWithInvalidate: return "flush and invalidate in one command";
    case PipeControlRule::DepthCountWithoutStall: return "depth count without depth stall";
    case PipeControlRule::WideImmediateIn4Dwords: return "64-bit immediate in the 4-dword form";
  }
  return "?";
}

uint32_t pipe_control_normalize(uint32_t flags) {
  constexpr uint32_t kCompanions = pc::kRenderTargetCacheFlush | pc::kDepthCacheFlush | pc::kPostSyncMask | pc::kStallAtPixelScoreboard |
                                   pc::kDepthStall;
  const bool alone = (flags & pc::kCsStall) != 0 && (flags & kCompanions) == 0;
  return flags | (alone ? pc::kStallAtPixelScoreboard : 0u);
}

PipeControlRule pipe_control_check(const PipeControl& c) {
  const uint32_t f = c.flags;
  const uint32_t post = f & pc::kPostSyncMask;
  if ((f & ~pc::kKnownBits) != 0) [[unlikely]] return PipeControlRule::UnknownBits;
  if (post != 0 && ((c.address & 7u) != 0 || c.address >= k4G)) [[unlikely]] return PipeControlRule::AddressNotAllowed;
  if (post == 0 && (c.address != 0 || c.data != 0)) [[unlikely]] return PipeControlRule::AddressWithoutPostSync;
  if ((f & pc::kDepthStall) && (f & (pc::kRenderTargetCacheFlush | pc::kDepthCacheFlush))) [[unlikely]]
    return PipeControlRule::DepthStallWithFlush;
  if (pipe_control_normalize(f) != f) [[unlikely]] return PipeControlRule::CsStallAlone;
  if ((f & pc::kTlbInvalidate) && (post == 0 || (f & pc::kCsStall) == 0)) [[unlikely]] return PipeControlRule::TlbWithoutPostSync;
  if ((f & pc::kFlushBits) && (f & pc::kInvalidateBits)) [[unlikely]] return PipeControlRule::FlushWithInvalidate;
  if (post == pc::kWriteDepthCount && (f & pc::kDepthStall) == 0) [[unlikely]] return PipeControlRule::DepthCountWithoutStall;
  if (c.form == PipeControlForm::Dword4 && c.data > 0xFFFFFFFFu) [[unlikely]] return PipeControlRule::WideImmediateIn4Dwords;
  return PipeControlRule::None;
}

MemStatus emit_pipe_control(IntelMemCommandWriter& w, const PipeControl& c, PipeControlRule* rule) {
  const PipeControlRule broken = pipe_control_check(c);
  if (rule) *rule = broken;
  if (broken != PipeControlRule::None) [[unlikely]] return MemStatus::BadArgument;
  const bool five = c.form == PipeControlForm::Dword5;
  const bool post = (c.flags & pc::kPostSyncMask) != 0;
  const uint32_t address = post ? (static_cast<uint32_t>(c.address) | pc::kAddressGgtt) : 0u;
  const uint32_t dwords[5] = {five ? kPipeControl5 : kPipeControl4, c.flags, address, static_cast<uint32_t>(c.data),
                              static_cast<uint32_t>(c.data >> 32)};
  if (!emit_all(w, dwords, five ? 5u : 4u)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus emit_preamble(IntelMemCommandWriter& w, uint64_t scratch) {
  if ((scratch & 7u) != 0 || scratch >= k4G) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(kPreambleDwords)) [[unlikely]] return MemStatus::NoSpace;
  PipeControl stall;
  stall.flags = pc::kCsStall | pc::kStallAtPixelScoreboard;
  PipeControl write;
  write.flags = pc::kWriteImmediate;
  write.address = scratch;
  MemStatus st = emit_pipe_control(w, stall);
  if (st == MemStatus::Ok) st = emit_pipe_control(w, write);
  return st;
}

MemStatus emit_pipe_control_with_preamble(IntelMemCommandWriter& w, const PipeControl& c, uint64_t scratch, PipeControlRule* rule) {
  const PipeControlRule broken = pipe_control_check(c);
  if (rule) *rule = broken;
  if (broken != PipeControlRule::None) [[unlikely]] return MemStatus::BadArgument;
  const bool preamble = pipe_control_needs_preamble(c.flags);
  if (preamble && ((scratch & 7u) != 0 || scratch >= k4G)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room((preamble ? kPreambleDwords : 0u) + pipe_control_dwords(c.form))) [[unlikely]] return MemStatus::NoSpace;
  MemStatus st = preamble ? emit_preamble(w, scratch) : MemStatus::Ok;
  if (st == MemStatus::Ok) st = emit_pipe_control(w, c);
  return st;
}

// ---------------------------------------------------------------- MI_FLUSH_DW

MemStatus emit_flush_dw_index(IntelMemCommandWriter& w, uint32_t flags, uint32_t index, uint32_t value) {
  constexpr uint32_t kAllowed = mi::kFlushDwInvalidateBsd | mi::kFlushDwInvalidateTlb;
  if ((flags & ~kAllowed) != 0 || (index & 7u) != 0 || index >= kStatusPageBytes) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t dwords[3] = {mi::kFlushDw3 | mi::kFlushDwStoreIndex | mi::kFlushDwWriteImmediate | flags, index | mi::kFlushDwGgtt, value};
  if (!emit_all(w, dwords, 3)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- recipes

namespace {

bool addresses_ok(Engine engine, const EngineAddresses& at) {
  const bool page_ok = (at.status_page & 0xFFFu) == 0 && at.status_page < k4G;
  const bool scratch_ok = engine != Engine::Render || ((at.scratch & 7u) == 0 && at.scratch < k4G);
  return page_ok && scratch_ok;
}

constexpr uint32_t kRenderFlush = pc::kRenderTargetCacheFlush | pc::kDepthCacheFlush | pc::kCsStall;
constexpr uint32_t kRenderInvalidate = pc::kTlbInvalidate | pc::kInstructionCacheInvalidate | pc::kTextureCacheInvalidate |
                                       pc::kVfCacheInvalidate | pc::kConstantCacheInvalidate | pc::kStateCacheInvalidate |
                                       pc::kWriteImmediate | pc::kCsStall;
constexpr uint32_t kRenderTailFlush = pc::kRenderTargetCacheFlush | pc::kDepthCacheFlush | pc::kDataCacheFlush | pc::kWriteImmediate |
                                      pc::kCsStall;

}  // namespace

uint32_t flush_dwords(Engine engine) { return engine == Engine::Render ? kPreambleDwords + 4u : kFlushDwDwords + 1u; }
uint32_t invalidate_dwords(Engine engine) { return flush_dwords(engine); }
uint32_t tail_dwords(Engine engine) { return engine == Engine::Render ? kPreambleDwords + 4u + 2u : kFlushDwDwords + 3u; }

MemStatus emit_flush(Engine engine, const EngineAddresses& at, IntelMemCommandWriter& w) {
  if (!addresses_ok(engine, at)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(flush_dwords(engine))) [[unlikely]] return MemStatus::NoSpace;
  if (engine == Engine::Render) {
    PipeControl flush;
    flush.flags = kRenderFlush;
    return emit_pipe_control_with_preamble(w, flush, at.scratch);
  }
  MemStatus st = emit_flush_dw_index(w, 0, kStatusScratchOffset, 0);
  if (st == MemStatus::Ok && !w.emit(mi::kNoop)) [[unlikely]] st = MemStatus::NoSpace;
  return st;
}

MemStatus emit_invalidate(Engine engine, const EngineAddresses& at, IntelMemCommandWriter& w) {
  if (!addresses_ok(engine, at)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(invalidate_dwords(engine))) [[unlikely]] return MemStatus::NoSpace;
  if (engine == Engine::Render) {
    // The preamble pair first (rule 5: TLB invalidate carries a post-sync write and so needs it), then the invalidates.
    PipeControl invalidate;
    invalidate.flags = kRenderInvalidate;
    invalidate.address = at.scratch;
    MemStatus st = emit_preamble(w, at.scratch);
    if (st == MemStatus::Ok) st = emit_pipe_control(w, invalidate);
    return st;
  }
  const uint32_t flags = mi::kFlushDwInvalidateTlb | (engine == Engine::Video ? mi::kFlushDwInvalidateBsd : 0u);
  MemStatus st = emit_flush_dw_index(w, flags, kStatusScratchOffset, 0);
  if (st == MemStatus::Ok && !w.emit(mi::kNoop)) [[unlikely]] st = MemStatus::NoSpace;
  return st;
}

MemStatus emit_tail(Engine engine, const EngineAddresses& at, uint32_t sequence, IntelMemCommandWriter& w) {
  if (!addresses_ok(engine, at)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(tail_dwords(engine))) [[unlikely]] return MemStatus::NoSpace;
  MemStatus st = MemStatus::Ok;
  if (engine == Engine::Render) {
    PipeControl breadcrumb;
    breadcrumb.flags = kRenderTailFlush;
    breadcrumb.address = at.status_page + kStatusSequenceOffset;
    breadcrumb.data = sequence;
    st = emit_preamble(w, at.scratch);
    if (st == MemStatus::Ok) st = emit_pipe_control(w, breadcrumb);
    const uint32_t end[2] = {mi::kUserInterrupt, mi::kNoop};
    if (st == MemStatus::Ok && !emit_all(w, end, 2)) [[unlikely]] st = MemStatus::NoSpace;
    return st;
  }
  st = emit_flush_dw_index(w, 0, kStatusSequenceOffset, sequence);
  // PRM Vol. 1 Part 4, 1.2.7: an identification MI_NOOP after the last MI_FLUSH_DW before the ring runs empty.
  const uint32_t end[3] = {mi::kNoop | mi::kNoopWriteId | (sequence & mi::kNoopIdMask), mi::kUserInterrupt, mi::kNoop};
  if (st == MemStatus::Ok && !emit_all(w, end, 3)) [[unlikely]] st = MemStatus::NoSpace;
  return st;
}

MemStatus emit_batch_start(IntelMemCommandWriter& w, uint64_t address, bool privileged) {
  if ((address & 3u) != 0 || address >= k4G) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t dwords[2] = {mi::kBatchBufferStart | (privileged ? 0u : mi::kBatchUnprivileged), static_cast<uint32_t>(address)};
  if (!emit_all(w, dwords, 2)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

uint32_t request_dwords(const Request& r) {
  return (r.switch_directory ? address_space_switch_dwords(r.engine) : 0u) + invalidate_dwords(r.engine) + kBatchStartDwords +
         tail_dwords(r.engine);
}

MemStatus emit_request(const Request& r, IntelMemCommandWriter& w) {
  if (!addresses_ok(r.engine, r.at) || (r.batch & 3u) != 0 || r.batch >= k4G) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(request_dwords(r))) [[unlikely]] return MemStatus::NoSpace;
  MemStatus st = r.switch_directory ? emit_address_space_switch(r.engine, r.at, r.directory_base, w) : MemStatus::Ok;
  if (st == MemStatus::Ok) st = emit_invalidate(r.engine, r.at, w);
  if (st == MemStatus::Ok) st = emit_batch_start(w, r.batch, r.privileged);
  if (st == MemStatus::Ok) st = emit_tail(r.engine, r.at, r.sequence, w);
  return st;
}

// ---------------------------------------------------------------- 10.4

bool directory_base_value(uint32_t slot, uint32_t* value) {
  constexpr uint32_t kSlots = (2u << 20) / 4u;   // 2 MiB of entries
  if ((slot % 16u) != 0 || slot > kSlots - 512u) [[unlikely]] return false;
  *value = (slot * 4u) << 10;
  return true;
}

uint32_t address_space_switch_dwords(Engine engine) {
  const uint32_t body = 4u + 4u + 3u + 4u;               // two loads, the store, the INSTPM load
  const uint32_t before = flush_dwords(engine);           // even
  const uint32_t padded = (before + body + 1u) & ~1u;     // step 6
  return padded + flush_dwords(engine) + invalidate_dwords(engine);
}

MemStatus emit_address_space_switch(Engine engine, const EngineAddresses& at, uint32_t directory_base, IntelMemCommandWriter& w) {
  if (!addresses_ok(engine, at) || (directory_base & 0xFFFFu) != 0) [[unlikely]] return MemStatus::BadArgument;
  // The store's target: the render engine's scratch, the status page's scratch slot on the others.
  const uint64_t store_target = engine == Engine::Render ? at.scratch : at.status_page + kStatusScratchOffset;
  if ((store_target & 3u) != 0 || store_target >= k4G) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(address_space_switch_dwords(engine))) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t base = engine_base(engine);
  const uint64_t start = w.count();
  MemStatus st = emit_flush(engine, at, w);
  const uint32_t body[15] = {
      mi::kNoop, mi::kLoadRegisterImm | 1u, base + reg::kRingPpDirDclv, kDirectoryValidAll,
      mi::kNoop, mi::kLoadRegisterImm | 1u, base + reg::kRingPpDirBase, directory_base,
      mi::kStoreRegisterMem | mi::kStoreRegisterMemGgtt, base + reg::kRingPpDirBase, static_cast<uint32_t>(store_target),
      mi::kNoop, mi::kLoadRegisterImm | 1u, base + reg::kRingInstpm, 0x02000200u,
  };
  if (st == MemStatus::Ok && !emit_all(w, body, 15)) [[unlikely]] st = MemStatus::NoSpace;
  if (st == MemStatus::Ok && ((w.count() - start) & 1u) != 0 && !w.emit(mi::kNoop)) [[unlikely]] st = MemStatus::NoSpace;
  if (st == MemStatus::Ok) st = emit_flush(engine, at, w);
  if (st == MemStatus::Ok) st = emit_invalidate(engine, at, w);
  return st;
}

// ---------------------------------------------------------------- 10.5

MemStatus context_switch_flags(const ContextSwitch& sw, uint32_t* flags) {
  if (sw.force_restore && !sw.saved_before) [[unlikely]] return MemStatus::BadArgument;   // force restore with restore inhibit
  *flags = ctx::kMustBeOne | ctx::kExtendedSave | (sw.saved_before ? ctx::kExtendedRestore : ctx::kRestoreInhibit) |
           (sw.force_restore ? ctx::kForceRestore : 0u);
  return MemStatus::Ok;
}

uint32_t context_switch_dwords(const ContextSwitch& sw) { return (sw.mappings_changed ? kPreambleDwords + 4u : 0u) + 4u; }

MemStatus emit_context_switch(const ContextSwitch& sw, IntelMemCommandWriter& w) {
  uint32_t flags = 0;
  MemStatus st = context_switch_flags(sw, &flags);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if ((sw.image & 0xFFFu) != 0 || sw.image >= k4G) [[unlikely]] return MemStatus::BadArgument;
  if (sw.mappings_changed && ((sw.scratch & 7u) != 0 || sw.scratch >= k4G)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(context_switch_dwords(sw))) [[unlikely]] return MemStatus::NoSpace;
  if (sw.mappings_changed) {
    PipeControl tlb;
    tlb.flags = pc::kTlbInvalidate | pc::kWriteImmediate | pc::kCsStall;
    tlb.address = sw.scratch;
    st = emit_preamble(w, sw.scratch);
    if (st == MemStatus::Ok) st = emit_pipe_control(w, tlb);
  }
  const uint32_t dwords[4] = {mi::kNoop, mi::kSetContext, static_cast<uint32_t>(sw.image) | flags, mi::kNoop};
  if (st == MemStatus::Ok && !emit_all(w, dwords, 4)) [[unlikely]] st = MemStatus::NoSpace;
  return st;
}

// ---------------------------------------------------------------- batch rules

bool batch_placement_ok(uint64_t address, uint64_t length, uint64_t address_space) {
  if ((address & 3u) != 0 || length == 0 || (length & 7u) != 0) [[unlikely]] return false;
  if (address >= address_space || length > address_space - address) [[unlikely]] return false;
  return batch_mapping_end(address, length) <= address_space;
}

uint64_t batch_mapping_end(uint64_t address, uint64_t length) {
  const uint64_t last = address + length - 4u;            // the last dword
  return (last & ~uint64_t{0xFFF}) + 2u * 4096u;          // its page and the page after it
}

RegisterAccess load_register_access(uint32_t offset) {
  if ((offset & 3u) != 0 || (offset >= 0x8800u && offset <= 0x88FFu) || offset >= 0xC0000u) return RegisterAccess::Forbidden;
  if (offset >= 0x40000u) return RegisterAccess::DisplayOneAtATime;
  return RegisterAccess::Allowed;
}

RegisterAccess store_register_access(uint32_t offset, bool display_readback) {
  if ((offset & 3u) != 0 || (offset >= 0x8800u && offset <= 0x88FFu)) return RegisterAccess::Forbidden;
  if (offset < 0x40000u) return RegisterAccess::Allowed;
  return display_readback && offset < 0xC0000u ? RegisterAccess::DisplayOneAtATime : RegisterAccess::Forbidden;
}

MemStatus emit_batch_end(IntelMemCommandWriter& w) {
  const uint32_t need = 1u + ((w.count() + 1u) & 1u);
  if (!w.room(need)) [[unlikely]] return MemStatus::NoSpace;
  if (!w.emit(mi::kBatchBufferEnd) || !w.pad_to(2)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen6
