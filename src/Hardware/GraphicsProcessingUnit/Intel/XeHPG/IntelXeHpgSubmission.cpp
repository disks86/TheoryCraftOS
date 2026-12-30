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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgSubmission.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgAuxTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandBuilder.hpp"

namespace hardware::intel_xehpg {

using intel_mem::EngineClass;
using intel_mem::IntelMemCommandWriter;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint64_t kAddressLimit = uint64_t{1} << 48;

// Register offsets from the engine base (10.1, 10.5; XeHPG.Registers.md).
constexpr uint32_t kGpr0 = 0x600, kCtxTimestamp = 0x3a8, kCmdBufCctl = 0x84;
constexpr uint32_t kDrawWatermark = 0x26c0, kDrawWatermarkValue = 0x3ff;

bool is_render_like(EngineClass c) { return c == EngineClass::Render || c == EngineClass::Compute; }

// MI_LOAD_REGISTER_IMM header for `count` registers, engine-relative (bit 19) and force-posted (bit 12) as 10.1 writes them.
constexpr uint32_t kLriHeader = 0x11000000u;
constexpr uint32_t kLriEngineRelative = 1u << 19, kLriForcePosted = 1u << 12;
constexpr uint32_t lri_header(uint32_t count) { return kLriHeader | (2 * count - 1) | kLriEngineRelative | kLriForcePosted; }
constexpr uint32_t kBatchBufferEndContext = 0x05000001;   // MI_BATCH_BUFFER_END with End Context

}  // namespace

// ---------------------------------------------------------------- 10.1

uint32_t context_image_pages(EngineClass engine_class) { return is_render_like(engine_class) ? 14 : 2; }

XeHpgStatus context_setup(const XeHpgIdentity& identity, const XeHpgEngine& engine, const XeHpgContextParams& p, intel_mem::ContextSetup* out) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (engine.engine_class == EngineClass::Other && engine.gt != GtKind::Media) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t pages = p.ring_size / kPage;
  if (p.ring_size == 0 || (p.ring_size % kPage) != 0 || (pages & (pages - 1)) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.pxp && !facts(identity.family()).pxp) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((p.pml4 % kPage) != 0 || p.pml4 == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  intel_mem::ContextSetup s;
  s.engine_class = engine.engine_class;
  s.instance = engine.instance;
  s.flavour = kContextFlavour;
  s.image_ggtt = p.image_ggtt;
  s.ring_ggtt = p.ring_ggtt;
  s.ring_size = p.ring_size;
  s.levels = 4;
  s.root = p.pml4;
  s.pxp = p.pxp;
  s.run_alone = p.run_alone;
  s.per_context_batch = p.per_context_batch;
  s.indirect_context_batch = p.indirect_context_batch;
  s.indirect_context_bytes = p.indirect_context_bytes;
  intel_mem::ContextImageLayout layout;
  if (intel_mem::context_image_layout(identity.mem(), engine.engine_class, kContextFlavour, &layout) != intel_mem::MemStatus::Ok) [[unlikely]]
    return XeHpgStatus::BadArgument;
  // The memory-and-submission unit's image size must be the one of 10.1 (both kernels agree on it).
  if (layout.image_pages != context_image_pages(engine.engine_class)) [[unlikely]] return XeHpgStatus::Invalid;
  *out = s;
  return XeHpgStatus::Ok;
}

namespace {

struct ExpectedRow {
  uint16_t dword;
  uint16_t offset;   // register offset from the engine base; 0: an LRI header with `count` registers; 0xFFFF: MI_NOOP
  uint8_t count;
};

// The layout table of 10.1 for the engine class, in the xe flavour this unit writes. Returns the number of rows; `*end` the dword of
// MI_BATCH_BUFFER_END.
uint32_t expected_layout(const XeHpgIdentity& identity, EngineClass c, ExpectedRow (&rows)[64], uint32_t* end) {
  uint32_t n = 0;
  auto lri = [&](uint16_t dword, uint8_t count) { rows[n++] = {dword, 0, count}; };
  auto reg = [&](uint16_t dword, uint16_t offset) { rows[n++] = {dword, offset, 0}; };
  auto noop = [&](uint16_t dword) { rows[n++] = {dword, 0xFFFF, 0}; };
  const bool copy = c == EngineClass::Copy;
  noop(0);
  lri(1, copy ? 13 : 15);
  constexpr uint16_t kFirst[] = {0x244, 0x34, 0x30, 0x38, 0x3c, 0x168, 0x140, 0x110, 0x1c0, 0x1c4, 0x1c8, 0x180, 0x2b4};
  uint16_t d = 2;
  for (uint16_t offset : kFirst) {
    reg(d, offset);
    d += 2;
  }
  if (copy) {
    for (uint16_t i = 0; i < 5; ++i) noop(static_cast<uint16_t>(0x1c + i));
  } else {
    reg(0x1c, 0x120);
    reg(0x1e, 0x124);
    noop(0x20);
  }
  lri(0x21, 9);
  reg(0x22, 0x3a8);
  constexpr uint16_t kPdps[] = {0x28c, 0x288, 0x284, 0x280, 0x27c, 0x278, 0x274, 0x270};
  d = 0x24;
  for (uint16_t offset : kPdps) {
    reg(d, offset);
    d += 2;
  }
  if (c != EngineClass::Render) {
    *end = 0x34;
    return n;
  }
  if (identity.dg2_class()) {
    lri(0x34, 3);
    reg(0x35, 0x1b0);
  } else {
    noop(0x34);
    noop(0x35);
    lri(0x36, 2);
  }
  reg(0x37, 0x5a8);
  reg(0x39, 0x5ac);
  for (uint16_t i = 0; i < 6; ++i) noop(static_cast<uint16_t>(0x3b + i));
  lri(0x41, 1);
  reg(0x42, 0x0c8);
  *end = 0x44;
  return n;
}

}  // namespace

XeHpgStatus check_context_image(const XeHpgIdentity& identity, const XeHpgEngine& engine, const XeHpgContextParams& p,
                                ArrayView<const uint32_t> state, bool fresh, uint32_t* bad_dword) {
  *bad_dword = 0;
  if (!identity.valid() || state.size() < 0x50) [[unlikely]] return XeHpgStatus::BadArgument;
  const EngineClass c = engine.engine_class;
  auto bad = [&](uint32_t dword) {
    *bad_dword = dword;
    return XeHpgStatus::Invalid;
  };
  if (fresh) {
    ExpectedRow rows[64];
    uint32_t end = 0;
    const uint32_t n = expected_layout(identity, c, rows, &end);
    for (uint32_t i = 0; i < n; ++i) {
      const ExpectedRow& r = rows[i];
      const uint32_t value = state[r.dword];
      if (r.offset == 0xFFFF) {
        if (value != 0) [[unlikely]] return bad(r.dword);
      } else if (r.offset == 0) {
        // The single LRI of 0x0c8 at the end of the render image: 10.1 names bit 12 for the image's LRIs; xe and i915 write this one
        // without it (see the status file), so either form is accepted there.
        const uint32_t want = lri_header(r.count);
        const bool tail = c == EngineClass::Render && r.dword == 0x41;
        if (value != want && !(tail && value == (want & ~kLriForcePosted))) [[unlikely]] return bad(r.dword);
      } else {
        // The offset is engine-relative (bit 19 of the LRI): the image holds base + offset, so only the low 12 bits name the register.
        if ((value & 0xFFFu) != r.offset) [[unlikely]] return bad(r.dword);
      }
    }
    if (state[end] != kBatchBufferEndContext) [[unlikely]] return bad(end);
  }
  // Initial values (10.1), at the value dword of each pair.
  uint32_t control = 0x00080008u | (fresh ? 0x00010001u : 0x00010000u);
  if (p.pxp) control |= 0x04000400u;
  if (p.run_alone) control |= 0x00800080u;
  if (state[0x03] != control) [[unlikely]] return bad(0x03);
  if (fresh && (state[0x05] != 0 || state[0x07] != 0)) [[unlikely]] return bad(state[0x05] != 0 ? 0x05 : 0x07);
  if (state[0x09] != static_cast<uint32_t>(p.ring_ggtt)) [[unlikely]] return bad(0x09);
  if (state[0x0b] != ((p.ring_size - static_cast<uint32_t>(kPage)) | 1u)) [[unlikely]] return bad(0x0b);
  // The per-context pointer: address | 1 (valid). Both kernels also set bit 2 ("force", not named in 10.1); it is accepted.
  const uint32_t per_ctx = p.per_context_batch ? (static_cast<uint32_t>(p.per_context_batch) | 1u) : 0u;
  if ((state[0x13] & ~4u) != per_ctx) [[unlikely]] return bad(0x13);
  const uint32_t indirect = p.indirect_context_batch ? (static_cast<uint32_t>(p.indirect_context_batch) | (p.indirect_context_bytes / 64)) : 0u;
  if (state[0x15] != indirect) [[unlikely]] return bad(0x15);
  if (p.indirect_context_batch && state[0x17] != (kIndirectContextOffset << 6)) [[unlikely]] return bad(0x17);
  if (fresh && state[0x23] != 0) [[unlikely]] return bad(0x23);
  if (state[0x31] != static_cast<uint32_t>(p.pml4 >> 32)) [[unlikely]] return bad(0x31);
  if (state[0x33] != static_cast<uint32_t>(p.pml4)) [[unlikely]] return bad(0x33);
  return XeHpgStatus::Ok;
}

XeHpgStatus context_descriptor(const XeHpgIdentity& identity, uint64_t image_ggtt, uint32_t software_id, bool force_restore, uint64_t* out) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (software_id < XeHpgSoftwareIds::kFirst || software_id > XeHpgSoftwareIds::kLast - 1) [[unlikely]] return XeHpgStatus::BadArgument;
  intel_mem::DescriptorFields f;
  f.context = image_ggtt;
  f.software_id = software_id;
  f.privileged = true;
  f.force_restore = force_restore;
  return from_mem_status(intel_mem::encode_descriptor(identity.mem(), f, out));
}

// ---------------------------------------------------------------- 10.3

uint32_t XeHpgSoftwareIds::next() {
  uint32_t old = __atomic_load_n(&last_, __ATOMIC_RELAXED);
  uint32_t id = 0;
  do {
    // 1 .. 65534: 0xffff is the hardware's "invalid / idle" ID in the descriptor (encode_descriptor refuses it).
    id = old >= kLast - 1 ? kFirst : old + 1;
  } while (!__atomic_compare_exchange_n(&last_, &old, id, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
  return id;
}

XeHpgStatus execlist_config(const XeHpgEngine& engine, ArrayView<uint32_t> status_page, uint64_t status_page_ggtt, intel_mem::ExeclistConfig* out) {
  if (status_page.size() < kPage / 4) [[unlikely]] return XeHpgStatus::BadArgument;
  if (status_page_ggtt == 0 || (status_page_ggtt % kPage) != 0 || status_page_ggtt >= k4G) [[unlikely]] return XeHpgStatus::BadArgument;
  intel_mem::ExeclistConfig c;
  c.engine_class = engine.engine_class;
  c.instance = engine.instance;
  c.flavour = intel_mem::DriverFlavour::Xe;
  c.status_page = status_page.first(kPage / 4);
  c.status_page_ggtt = status_page_ggtt;
  *out = c;
  return XeHpgStatus::Ok;
}

XeHpgStatus emit_idle_ring(IntelMemCommandWriter& w) {
  if (!w.room(2)) [[unlikely]] return XeHpgStatus::NoSpace;
  return w.emit(0u) && w.emit(0u) ? XeHpgStatus::Ok : XeHpgStatus::NoSpace;
}

// ---------------------------------------------------------------- 10.4

namespace {

bool aux_applies(const XeHpgIdentity& identity, const XeHpgEngine& e) {
  AuxEngineRegisters regs;
  return facts(identity.family()).aux_map_ccs && aux_engine_registers(e.engine_class, e.instance, &regs);
}

bool valid_job(const XeHpgIdentity& identity, const XeHpgJob& j) {
  if (!identity.valid() || j.engine == nullptr || j.engine->engine_class == EngineClass::Other) return false;
  if (j.status_page == 0 || (j.status_page % kPage) != 0 || j.status_page >= k4G) return false;
  if (j.payload.size() > kMaxJobPayloadDwords) return false;
  if (j.payload.size() == 0 && ((j.batch & 3) != 0 || j.batch >= kAddressLimit)) return false;
  if (j.user_fence && ((j.user_fence_address & 7) != 0 || j.user_fence_address >= kAddressLimit)) return false;
  return true;
}

// PIPE_CONTROL (6 dwords) with dword 0 and dword 1 flag fields, an address and immediate data.
bool pipe_control(IntelMemCommandWriter& w, uint32_t dw0_flags, uint32_t dw1_flags, uint64_t address, uint64_t data) {
  namespace pc = cmd::pipe_control;
  XeHpgPacket<pc::kDwords> p(pc::kHeader | dw0_flags);
  p.set(Field{1, 0, 32, FieldKind::Value}, dw1_flags);
  p.set(pc::kAddress, address);
  p.set(pc::kImmediateData, data);
  return p.emit(w);
}

// MI_FLUSH_DW (5 dwords) with a post-sync immediate write to a GGTT address.
bool flush_dw(IntelMemCommandWriter& w, bool tlb_invalidate, uint64_t address, uint64_t data) {
  namespace fd = cmd::mi_flush_dw;
  XeHpgPacket<fd::kDwords> p(fd::kHeader);
  p.set(fd::kPostSyncOperation, 1);
  p.flag(fd::kTlbInvalidate, tlb_invalidate);
  p.set(fd::kDestinationAddressType, 1);
  p.set(fd::kAddress, address);
  p.set(fd::kImmediateData, data);
  return p.emit(w);
}

bool store_dword_ggtt(IntelMemCommandWriter& w, uint64_t address, uint32_t value) {
  namespace sd = cmd::mi_store_data_imm;
  XeHpgPacket<4> p(sd::kHeader);
  p.flag(sd::kUseGlobalGtt, true);
  p.set(sd::kAddress, address);
  p.set(Field{3, 0, 32, FieldKind::Value}, value);
  return p.emit(w);
}

bool store_qword_ppgtt(IntelMemCommandWriter& w, uint64_t address, uint64_t value) {
  namespace sd = cmd::mi_store_data_imm;
  // The qword form is one dword longer than the companion's 4-dword length: Immediate Data covers dwords 3-4.
  XeHpgPacket<5> p((sd::kHeader & ~0x3FFu) | (5u - sd::kBias));
  p.set(sd::kStoreQword, 1);
  p.set(sd::kAddress, address);
  p.set(sd::kImmediateData, value);
  return p.emit(w);
}

bool batch_start(IntelMemCommandWriter& w, uint64_t address, bool ppgtt) {
  namespace bb = cmd::mi_batch_buffer_start;
  XeHpgPacket<bb::kDwords> p(bb::kHeader);
  p.set(bb::kAddressSpaceIndicator, ppgtt ? 1 : 0);
  p.set(bb::kBatchBufferStartAddress, address);
  return p.emit(w);
}

// PIPE_CONTROL bits (XeHPG.Commands.md, dword 0 and dword 1).
constexpr uint32_t kPc0HdcFlush = 1u << 9, kPc0L3ReadOnlyInvalidate = 1u << 10;
constexpr uint32_t kPcDepthFlush = 1u << 0, kPcStateInvalidate = 1u << 2, kPcConstantInvalidate = 1u << 3, kPcVfInvalidate = 1u << 4;
constexpr uint32_t kPcDcFlush = 1u << 5, kPcFlushEnable = 1u << 7, kPcTextureInvalidate = 1u << 10, kPcInstructionInvalidate = 1u << 11;
constexpr uint32_t kPcRenderTargetFlush = 1u << 12, kPcWriteImmediate = 1u << 14, kPcTlbInvalidate = 1u << 18, kPcCsStall = 1u << 20;
constexpr uint32_t kPcStoreDataIndex = 1u << 21, kPcGgtt = 1u << 24, kPcTileFlush = 1u << 28, kPcCommandInvalidate = 1u << 29;

constexpr uint32_t kMiArbOff = 0x04000000, kMiArbOn = 0x04000001, kMiArbCheck = 0x02800000, kMiUserInterrupt = 0x01000000;

// 10.5: MI_ATOMIC (inline data, CS stall, GGTT, move) of 1 to the PPHWSP's switch-out dword, then MI_SEMAPHORE_WAIT (GGTT, poll, equal) for
// it to become 0 again.
constexpr uint32_t kGucTailDwords = 11 + 4;

bool emit_guc_tail(IntelMemCommandWriter& w, uint64_t status_page) {
  namespace at = cmd::mi_atomic;
  // With inline data the command carries its operand dwords 3 to 10 (XeHPG.Commands.md): 11 dwords, DWord Length 9.
  XeHpgPacket<11> a((at::kHeader & ~0xFFu) | (11 - at::kBias));
  a.set(at::kAtomicOpcode, 0x04);   // MOVE
  a.flag(at::kInlineData, true);
  a.flag(at::kCsStall, true);
  a.set(at::kMemoryType, 1);
  a.set(at::kMemoryAddress, status_page + kHwspGucSwitchOut);
  a.set(at::kOperand1DataDword0, 1);
  namespace sw = cmd::mi_semaphore_wait;
  XeHpgPacket<sw::kDwords> s(sw::kHeader);
  s.set(sw::kCompareOperation, 4);   // SAD_EQUAL_SDD
  s.set(sw::kWaitMode, 1);
  s.set(sw::kMemoryType, 1);
  s.set(sw::kSemaphoreDataDword, 0);
  s.set(sw::kSemaphoreAddress, status_page + kHwspGucSwitchOut);
  return a.ok() && s.ok() && a.emit(w) && s.emit(w);
}

}  // namespace

bool needs_guc_switch_out_tail(const XeHpgIdentity& identity, const XeHpgEngine& engine, bool guc_submission) {
  return guc_submission && identity.dg2_class() && engine.engine_class == EngineClass::Compute;
}

uint32_t job_dwords(const XeHpgIdentity& identity, const XeHpgJob& j) {
  if (j.engine == nullptr) return 0;
  const bool render = is_render_like(j.engine->engine_class);
  uint32_t n = 1;                                            // 1.
  n += render ? 6 : 5;                                       // 2.
  n += aux_applies(identity, *j.engine) ? kAuxInvalidateDwords : 0;   // 3.
  n += 1 + 4 + 1;                                            // 4., 5., 7.
  n += j.payload.size() != 0 ? static_cast<uint32_t>(j.payload.size()) : 3;   // 6.
  if (render) n += 6 + 6;                                    // 8., 9.
  n += j.user_fence ? 5 : 0;                                 // 10.
  n += render ? 6 : 5;                                       // 11.
  n += 1 + 1;                                                // 12., 13.
  n += needs_guc_switch_out_tail(identity, *j.engine, j.guc_submission) ? kGucTailDwords : 0;
  n += 1;                                                    // 14.
  return (n + 1) & ~1u;
}

XeHpgStatus emit_job(const XeHpgIdentity& identity, const XeHpgJob& j, IntelMemCommandWriter& w) {
  if (!valid_job(identity, j)) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t total = job_dwords(identity, j);
  if (!w.room(total)) [[unlikely]] return XeHpgStatus::NoSpace;
  const uint64_t start = w.count();
  const XeHpgEngine& e = *j.engine;
  const bool render = is_render_like(e.engine_class);
  const bool compute = e.engine_class == EngineClass::Compute;
  bool ok = w.emit(kArbCheckPreParserDisable);   // 1.
  if (render) {
    // 2. Invalidate, post-sync write to the PPHWSP scratch through the status-page index.
    uint32_t dw1 = kPcCommandInvalidate | kPcInstructionInvalidate | kPcTextureInvalidate | kPcConstantInvalidate | kPcStateInvalidate |
                   kPcWriteImmediate | kPcStoreDataIndex | kPcCsStall | (j.tlb_invalidate ? kPcTlbInvalidate : 0u);
    if (!compute) dw1 |= kPcVfInvalidate;
    ok = ok && pipe_control(w, kPc0L3ReadOnlyInvalidate, dw1, kHwspScratch, 0);
  } else {
    ok = ok && flush_dw(w, j.tlb_invalidate, j.status_page + kHwspScratch, 0);
  }
  // 3.
  if (ok && aux_applies(identity, e))
    ok = emit_aux_invalidate(identity, w, e.engine_class, e.instance, true) == XeHpgStatus::Ok;
  ok = ok && w.emit(kArbCheckPreParserEnable);                             // 4.
  ok = ok && store_dword_ggtt(w, j.status_page + kHwspStarted, j.sequence);   // 5.
  if (j.payload.size() != 0) ok = ok && w.emit(j.payload);                 // 6. (the caller's batch start)
  else ok = ok && batch_start(w, j.batch, j.ppgtt);
  ok = ok && w.emit(kMiArbOff);                                            // 7.
  if (render) {
    ok = ok && pipe_control(w, 0, kPcDepthFlush, 0, 0);                   // 8. Wa_14016712196 (every part of this family)
    // 9. The end-of-job flush; the compute engine has no render target, depth or tile caches.
    uint32_t dw1 = kPcDcFlush | kPcFlushEnable | kPcCsStall;
    if (!compute) dw1 |= kPcTileFlush | kPcRenderTargetFlush | kPcDepthFlush;
    ok = ok && pipe_control(w, kPc0HdcFlush, dw1, 0, 0);
  }
  if (j.user_fence) ok = ok && store_qword_ppgtt(w, j.user_fence_address, j.user_fence_value);   // 10.
  if (render) ok = ok && pipe_control(w, 0, kPcWriteImmediate | kPcGgtt | kPcFlushEnable | kPcCsStall, j.status_page + kHwspCompleted, j.sequence);
  else ok = ok && flush_dw(w, false, j.status_page + kHwspCompleted, j.sequence);   // 11.
  ok = ok && w.emit(kMiUserInterrupt) && w.emit(kMiArbOn);                  // 12., 13.
  if (ok && needs_guc_switch_out_tail(identity, e, j.guc_submission)) ok = emit_guc_tail(w, j.status_page);
  ok = ok && w.emit(kMiArbCheck);                                          // 14.
  if (ok && ((w.count() - start) & 1u) != 0) ok = w.emit(0u);
  if (!ok || w.count() - start != total) [[unlikely]] return XeHpgStatus::NoSpace;
  return XeHpgStatus::Ok;
}

// ---------------------------------------------------------------- 10.5

XeHpgStatus build_indirect_context_batch(const XeHpgIdentity& identity, const XeHpgEngine& e, const intel_mem::IntelMemLogicalContext& context,
                                         ArrayView<uint32_t> page, uint32_t* bytes) {
  if (!identity.valid() || context.table() == nullptr) [[unlikely]] return XeHpgStatus::NotReady;
  const intel_mem::IntelMemDevice device = identity.mem();
  const int32_t timestamp = intel_mem::context_value_slot(*context.table(), kCtxTimestamp);
  const int32_t gpr0 = intel_mem::context_gpr0_slot(device, e.engine_class);
  const int32_t cctl = intel_mem::context_cmd_buf_cctl_slot(device, e.engine_class);
  if (timestamp < 0 || gpr0 < 0 || (e.engine_class == EngineClass::Render && cctl < 0)) [[unlikely]] return XeHpgStatus::Invalid;
  intel_mem::IntelMemContextBatch batch(page);
  IntelMemCommandWriter& w = batch.writer();
  const intel_mem::IntelMemCommands mi(device);
  const intel_mem::RegisterCommandFlags image{true, true};   // GGTT, engine-relative register
  // 1. CTX_TIMESTAMP from the image, through GPR0, twice (the first write can be lost).
  bool ok = mi.load_register_mem(w, kGpr0, context.state_ggtt(static_cast<uint32_t>(timestamp)), image) == intel_mem::MemStatus::Ok;
  ok = ok && mi.load_register_reg(w, kGpr0, kCtxTimestamp, true, true) == intel_mem::MemStatus::Ok;
  ok = ok && mi.load_register_reg(w, kGpr0, kCtxTimestamp, true, true) == intel_mem::MemStatus::Ok;
  // 2. Render: RING_CMD_BUF_CCTL through GPR0; then GPR0 itself from the image.
  if (e.engine_class == EngineClass::Render) {
    ok = ok && mi.load_register_mem(w, kGpr0, context.state_ggtt(static_cast<uint32_t>(cctl)), image) == intel_mem::MemStatus::Ok;
    ok = ok && mi.load_register_reg(w, kGpr0, kCmdBufCctl, true, true) == intel_mem::MemStatus::Ok;
  }
  ok = ok && mi.load_register_mem(w, kGpr0, context.state_ggtt(static_cast<uint32_t>(gpr0)), image) == intel_mem::MemStatus::Ok;
  // 3. Wa_16013000631 (DG2-G11 dies, ATS-M75 included): render, and compute engines.
  if (ok && identity.die() == Die::G11 && is_render_like(e.engine_class)) ok = pipe_control(w, 0, kPcInstructionInvalidate, 0, 0);
  // 4.
  if (ok && aux_applies(identity, e)) ok = emit_aux_invalidate(identity, w, e.engine_class, e.instance, true) == XeHpgStatus::Ok;
  // 5. Wa_16014892111: render of DG2, and of 12.70 / 12.71 before B0.
  const bool early_mtl = (identity.graphics_version == 1270 || identity.graphics_version == 1271) && identity.graphics_stepping < Stepping{Stepping::kB0};
  if (ok && e.engine_class == EngineClass::Render && (identity.dg2_class() || early_mtl))
    ok = mi.load_register_imm(w, kDrawWatermark, kDrawWatermarkValue) == intel_mem::MemStatus::Ok;
  if (!ok) [[unlikely]] return XeHpgStatus::NoSpace;
  return from_mem_status(batch.finish(true, bytes));
}

bool needs_copy_restore_blit(const XeHpgIdentity& identity, const XeHpgEngine& engine) {
  return engine.engine_class == EngineClass::Copy && identity.graphics_version >= 1255 && identity.graphics_version <= 1271;
}

XeHpgStatus emit_copy_restore_blit(const XeHpgIdentity& identity, uint64_t scratch, IntelMemCommandWriter& w) {
  if (!identity.valid() || (scratch % kPage) != 0 || scratch >= kAddressLimit) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t mocs = facts(identity.family()).uncached_mocs;
  const uint32_t blit[kCopyRestoreBlitDwords] = {0x5100000e, (mocs << 22) | 0x3f, 0, 0x00040001, static_cast<uint32_t>(scratch),
                                                 static_cast<uint32_t>(scratch >> 32), 0, 0, 0, 0, 0, 0, 0, 0x20004004, 0x00000010, 0};
  if (!w.room(kCopyRestoreBlitDwords)) [[unlikely]] return XeHpgStatus::NoSpace;
  return w.emit(ArrayView<const uint32_t>(blit)) ? XeHpgStatus::Ok : XeHpgStatus::NoSpace;
}

XeHpgStatus build_per_context_batch(const XeHpgIdentity& identity, const XeHpgEngine& e, uint64_t scratch, ArrayView<uint32_t> page,
                                    uint32_t* bytes, bool* needed) {
  *needed = false;
  *bytes = 0;
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!needs_copy_restore_blit(identity, e)) return XeHpgStatus::Ok;
  intel_mem::IntelMemContextBatch batch(page);
  if (XeHpgStatus st = emit_copy_restore_blit(identity, scratch, batch.writer()); st != XeHpgStatus::Ok) [[unlikely]] return st;
  const XeHpgStatus st = from_mem_status(batch.finish(false, bytes));
  *needed = st == XeHpgStatus::Ok;
  return st;
}

}  // namespace hardware::intel_xehpg
