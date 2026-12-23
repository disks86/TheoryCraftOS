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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPackets.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;
using namespace xcmd;

namespace {

constexpr uint32_t kMaxLriRegisters = 128;    // DWord Length (bits 7:0) = 2n - 1
constexpr uint32_t kOffsetLimit = 1u << 23;   // Register Offset bits 22:2
constexpr uint32_t kContextImageLimit = 0x1000;
constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kGpr0 = 0x600, kCtxTimestamp = 0x3a8, kCmdBufCctl = 0x84;
constexpr uint32_t kCsDebugMode2 = 0x20d8, kCsDebugMode2Value = 0x00400040;   // Wa_18022495364
constexpr uint32_t kRenderAuxInvalidate = 0x4208;

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

bool offset_ok(uint32_t offset, XeLpRegisterAccess access) {
  if ((offset & 3) != 0 || offset >= kOffsetLimit) return false;
  return !(access.in_context_image && access.engine_relative && offset >= kContextImageLimit);
}

uint32_t access_bits(XeLpRegisterAccess access) { return (access.engine_relative ? kEngineRelative : 0u) | (access.remap ? kRemap : 0u); }

[[nodiscard]] MemStatus put(IntelMemCommandWriter& w, ArrayView<const uint32_t> dwords) {
  if (!w.room(dwords.size())) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  return w.emit(dwords) ? MemStatus::Ok : MemStatus::NoSpace;
}

template <uint64_t N>
[[nodiscard]] MemStatus put(IntelMemCommandWriter& w, const uint32_t (&dwords)[N]) {
  return put(w, ArrayView<const uint32_t>(dwords, N));
}

bool xelp_engine(EngineClass engine, uint32_t instance) {
  switch (engine) {
    case EngineClass::Render: case EngineClass::Copy: case EngineClass::VideoEnhance: return instance == 0;
    case EngineClass::Video: return instance == 0 || instance == 2;
    default: return false;
  }
}

bool is_render(EngineClass engine) { return engine == EngineClass::Render; }

uint32_t engine_flush_bits(EngineClass engine, bool invalidate) {
  uint32_t bits = kFlushStoreIndex | kFlushPostSyncDword;
  if (engine == EngineClass::Video) bits |= kFlushInvalidateBsd;
  if (invalidate) bits |= kFlushInvalidateTlb | (engine == EngineClass::Copy ? kFlushCcs : 0u);
  return bits;
}

// The four dwords of MI_FLUSH_DW storing 0 into the per-process status page's scratch dword.
[[nodiscard]] MemStatus engine_flush_dw(IntelMemCommandWriter& w, EngineClass engine, bool invalidate) {
  const uint32_t dwords[] = {kFlushDw | engine_flush_bits(engine, invalidate), kScratchByte, 0u, 0u};
  return put(w, dwords);
}

constexpr uint32_t kPipeControlDwords = 6, kFlushDwDwords = 4, kArbDwords = 1, kLriOneDwords = 3, kPollDwords = 5;
constexpr uint32_t kLrmDwords = 4, kLrrDwords = 3, kStoreDwordDwords = 4, kBatchStartDwords = 3, kSemaphoreDwords = 5;

}  // namespace

// ---------------------------------------------------------------- register commands

uint32_t lri_header(uint32_t registers, XeLpRegisterAccess access, bool posted) {
  return kLoadRegisterImm | access_bits(access) | (posted ? kPosted : 0u) | ((2 * registers - 1) & 0xFFu);
}

MemStatus emit_lri(IntelMemCommandWriter& w, ArrayView<const RegisterWrite> writes, XeLpRegisterAccess access, bool posted) {
  if (writes.empty() || writes.size() > kMaxLriRegisters) [[unlikely]] return MemStatus::BadArgument;
  for (const RegisterWrite& r : writes)
    if (!offset_ok(r.offset, access)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(1 + 2 * writes.size())) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  bool ok = w.emit(lri_header(static_cast<uint32_t>(writes.size()), access, posted));
  for (const RegisterWrite& r : writes) ok = ok && w.emit(r.offset) && w.emit(r.value);
  return ok ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus emit_lri(IntelMemCommandWriter& w, uint32_t offset, uint32_t value, XeLpRegisterAccess access) {
  const RegisterWrite one[1] = {{offset, value}};
  return emit_lri(w, ArrayView<const RegisterWrite>(one, 1), access, false);
}

namespace {

[[nodiscard]] MemStatus register_memory(IntelMemCommandWriter& w, uint32_t header, uint32_t offset, uint64_t address, bool ggtt,
                                        XeLpRegisterAccess access) {
  if (!offset_ok(offset, access) || (address & 3) != 0 || address >= kAddressLimit) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t dwords[] = {header | (ggtt ? kGgtt : 0u) | access_bits(access), offset, lo32(address), hi32(address)};
  return put(w, dwords);
}

}  // namespace

MemStatus emit_lrm(IntelMemCommandWriter& w, uint32_t offset, uint64_t address, bool ggtt, XeLpRegisterAccess access) {
  return register_memory(w, kLoadRegisterMem, offset, address, ggtt, access);
}

MemStatus emit_srm(IntelMemCommandWriter& w, uint32_t offset, uint64_t address, bool ggtt, XeLpRegisterAccess access) {
  return register_memory(w, kStoreRegisterMem, offset, address, ggtt, access);
}

MemStatus emit_lrr(IntelMemCommandWriter& w, uint32_t source, uint32_t destination, XeLpRegisterAccess source_access,
                   XeLpRegisterAccess destination_access) {
  if (!offset_ok(source, source_access) || !offset_ok(destination, destination_access)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t header = kLoadRegisterReg | (source_access.engine_relative ? kSourceRelative : 0u) | (source_access.remap ? kSourceRemap : 0u) |
                          (destination_access.engine_relative ? kEngineRelative : 0u) | (destination_access.remap ? kRemap : 0u);
  const uint32_t dwords[] = {header, source, destination};
  return put(w, dwords);
}

// ---------------------------------------------------------------- PIPE_CONTROL, semaphores

MemStatus emit_pipe_control(IntelMemCommandWriter& w, uint32_t dword0, uint32_t flags, uint64_t address, uint64_t value, bool ggtt) {
  if ((dword0 & ~kPc0HdcPipelineFlush) != 0 || (flags & kPcGgtt) != 0) [[unlikely]] return MemStatus::BadArgument;
  const bool post_sync = (flags & kPcPostSyncMask) != 0;
  if (post_sync && (address & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (ggtt && (flags & kPcStoreDataIndex) != 0) [[unlikely]] return MemStatus::BadArgument;   // the address is a status-page offset then
  if (address >= kAddressLimit) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t dwords[] = {kPipeControl | dword0, flags | (ggtt ? kPcGgtt : 0u), lo32(address), hi32(address), lo32(value), hi32(value)};
  return put(w, dwords);
}

MemStatus emit_register_poll(IntelMemCommandWriter& w, uint32_t offset, uint32_t data) {
  if ((offset & 3) != 0 || offset >= kOffsetLimit) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t dwords[] = {kSemaphoreWaitToken | kSemRegisterPoll | kSemPollMode | kSemCompareEqual, data, offset, 0u, 0u};
  return put(w, dwords);
}

// ---------------------------------------------------------------- aux table

bool aux_registers(EngineClass engine, uint32_t instance, XeLpAuxRegisters* out) {
  if (out == nullptr || !xelp_engine(engine, instance)) [[unlikely]] return false;
  switch (engine) {
    case EngineClass::Render: *out = {0x4200, 0x4208}; return true;
    case EngineClass::Copy: *out = {0, 0x4248}; return true;
    case EngineClass::VideoEnhance: *out = {0x4230, 0x4238}; return true;
    case EngineClass::Video: *out = instance == 0 ? XeLpAuxRegisters{0x4210, 0x4218} : XeLpAuxRegisters{0x4290, 0x4298}; return true;
    default: return false;
  }
}

MemStatus emit_aux_table_base(IntelMemCommandWriter& w, EngineClass engine, uint32_t instance, uint64_t l3_address) {
  XeLpAuxRegisters regs;
  if (!aux_registers(engine, instance, &regs)) [[unlikely]] return MemStatus::BadArgument;
  if (regs.base == 0) [[unlikely]] return MemStatus::Unsupported;   // the blitter has no aux-table base on 12.0 (5.1)
  if ((l3_address & (kAuxTableAlignment - 1)) != 0 || l3_address >= kAddressLimit) [[unlikely]] return MemStatus::BadArgument;
  const RegisterWrite writes[] = {{regs.base, lo32(l3_address)}, {regs.base + 4, hi32(l3_address)}};
  return emit_lri(w, ArrayView<const RegisterWrite>(writes, 2));
}

MemStatus emit_aux_table_base_any_video(IntelMemCommandWriter& w, uint64_t l3_address) {
  if ((l3_address & (kAuxTableAlignment - 1)) != 0 || l3_address >= kAddressLimit) [[unlikely]] return MemStatus::BadArgument;
  const RegisterWrite writes[] = {{0x4210, lo32(l3_address)}, {0x4214, hi32(l3_address)}, {0x4290, lo32(l3_address)}, {0x4294, hi32(l3_address)}};
  return emit_lri(w, ArrayView<const RegisterWrite>(writes, 4));
}

uint32_t aux_invalidate_dwords() { return kLriOneDwords + kPollDwords; }

MemStatus emit_aux_invalidate(IntelMemCommandWriter& w, EngineClass engine, uint32_t instance, bool remap) {
  XeLpAuxRegisters regs;
  if (!aux_registers(engine, instance, &regs)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(aux_invalidate_dwords())) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  XeLpRegisterAccess access;
  access.remap = remap;
  const MemStatus st = emit_lri(w, regs.invalidate, 1, access);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return emit_register_poll(w, regs.invalidate, 0);
}

MemStatus emit_render_aux_table_invalidate(IntelMemCommandWriter& w, bool compute) {
  if (!w.room(kPipeControlDwords + aux_invalidate_dwords())) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  uint32_t flags = kPcDcFlush | kPcL3FabricFlush | kPcCsStall;
  if (!compute) flags |= kPcRenderTargetFlush | kPcDepthCacheFlush | kPcDepthStall;   // depth stall: Wa_1409600907
  MemStatus st = emit_pipe_control(w, 0, flags);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = emit_lri(w, kRenderAuxInvalidate, 1);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return emit_register_poll(w, kRenderAuxInvalidate, 0);
}

// ---------------------------------------------------------------- flushes

uint32_t render_flush_flags(bool l3_fabric_flush) {
  return (l3_fabric_flush ? kPcL3FabricFlush : 0u) | kPcTileCacheFlush | kPcRenderTargetFlush | kPcDepthCacheFlush | kPcDepthStall | kPcDcFlush |
         kPcFlushEnable | kPcStoreDataIndex | kPcQwordWrite | kPcCsStall;
}

uint32_t render_invalidate_flags() {
  return kPcCommandCacheInvalidate | kPcTlbInvalidate | kPcInstructionCacheInvalidate | kPcTextureCacheInvalidate | kPcVfCacheInvalidate |
         kPcConstantCacheInvalidate | kPcStateCacheInvalidate | kPcStoreDataIndex | kPcQwordWrite | kPcCsStall;
}

namespace {

constexpr uint32_t render_invalidate_dwords() { return kPipeControlDwords + kArbDwords + kPipeControlDwords + kLriOneDwords + kPollDwords + kArbDwords; }
constexpr uint32_t engine_invalidate_dwords() { return kArbDwords + kFlushDwDwords + kLriOneDwords + kPollDwords + kArbDwords; }

[[nodiscard]] MemStatus arb_pre_parser(IntelMemCommandWriter& w, bool disable) {
  const uint32_t dwords[] = {kArbCheck | kArbPreParserMask | (disable ? 1u : 0u)};
  return put(w, dwords);
}

}  // namespace

MemStatus emit_render_invalidate(IntelMemCommandWriter& w, bool flush_l3) {
  if (!w.room(render_invalidate_dwords())) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  MemStatus st = emit_pipe_control(w, kPc0HdcPipelineFlush, render_flush_flags(flush_l3), kScratchByte);   // 0.
  if (st == MemStatus::Ok) st = arb_pre_parser(w, true);                                                  // 1.
  if (st == MemStatus::Ok) st = emit_pipe_control(w, 0, render_invalidate_flags(), kScratchByte);         // 2.
  if (st == MemStatus::Ok) st = emit_aux_invalidate(w, EngineClass::Render, 0, true);                     // 3.
  if (st == MemStatus::Ok) st = arb_pre_parser(w, false);                                                 // 4.
  return st;
}

MemStatus emit_render_flush(IntelMemCommandWriter& w) {
  return emit_pipe_control(w, kPc0HdcPipelineFlush, render_flush_flags(true), kScratchByte);
}

MemStatus emit_engine_flush(IntelMemCommandWriter& w, EngineClass engine, uint32_t instance, bool invalidate) {
  if (is_render(engine) || !xelp_engine(engine, instance)) [[unlikely]] return MemStatus::BadArgument;
  if (!invalidate) return engine_flush_dw(w, engine, false);
  if (!w.room(engine_invalidate_dwords())) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  MemStatus st = arb_pre_parser(w, true);
  if (st == MemStatus::Ok) st = engine_flush_dw(w, engine, true);
  if (st == MemStatus::Ok) st = emit_aux_invalidate(w, engine, instance, true);
  if (st == MemStatus::Ok) st = arb_pre_parser(w, false);
  return st;
}

// ---------------------------------------------------------------- request framing

uint32_t request_dwords(const XeLpRequest& r) {
  const bool render = is_render(r.engine);
  uint32_t n = kStoreDwordDwords + 1 + kArbDwords;                                                     // start marker
  if (r.invalidate) n += render ? render_invalidate_dwords() : engine_invalidate_dwords();           // invalidation
  n += kArbDwords + kBatchStartDwords + kArbDwords + 1;                                               // batch
  n += render ? 2 * kPipeControlDwords : kFlushDwDwords + kStoreDwordDwords;                          // end marker
  n += 1 + kArbDwords;                                                                                // user interrupt, arbitration on
  if (r.preempt_busy_wait) n += kArbDwords + kSemaphoreDwords;
  n += kArbDwords + 1;                                                                                // final MI_ARB_CHECK, MI_NOOP
  return (n + 1) & ~1u;                                                                               // the ring tail is qword aligned
}

MemStatus emit_request(IntelMemCommandWriter& w, const XeLpRequest& r) {
  if (!xelp_engine(r.engine, r.instance) || r.sequence == 0) [[unlikely]] return MemStatus::BadArgument;
  if (r.sequence_address == 0 || (r.sequence_address & 7) != 0 || r.sequence_address >= (uint64_t{1} << 32)) [[unlikely]] return MemStatus::BadArgument;
  if (r.preempt_busy_wait && (r.preempt_address == 0 || (r.preempt_address & 3) != 0 || r.preempt_address >= (uint64_t{1} << 32))) [[unlikely]]
    return MemStatus::BadArgument;
  if ((r.batch & 3) != 0 || r.batch >= kAddressLimit) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t total = request_dwords(r);
  if (!w.room(total)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint64_t start = w.count();
  const bool render = is_render(r.engine);
  MemStatus st = MemStatus::Ok;
  auto step = [&](MemStatus s) {
    if (st == MemStatus::Ok) st = s;
  };
  // Request start marker.
  {
    const uint32_t d[] = {kStoreDwordImm | kGgtt, lo32(r.sequence_address), hi32(r.sequence_address), r.sequence - 1, kNoop, kArbCheck};
    step(put(w, d));
  }
  // Invalidation.
  if (r.invalidate) step(render ? emit_render_invalidate(w, r.flush_l3) : emit_engine_flush(w, r.engine, r.instance, true));
  // The batch, with arbitration only inside it.
  {
    const uint32_t d[] = {kArbOnOff | 1u, kBatchBufferStart | (r.user_batch ? kBatchPpgtt : 0u), lo32(r.batch), hi32(r.batch), kArbOnOff, kNoop};
    step(put(w, d));
  }
  // Request end marker.
  if (render) {
    step(emit_pipe_control(w, kPc0HdcPipelineFlush,
                           kPcCsStall | kPcTlbInvalidate | kPcTileCacheFlush | kPcRenderTargetFlush | kPcDepthCacheFlush | kPcDcFlush | kPcFlushEnable |
                               kPcL3FabricFlush | kPcDepthStall));
    step(emit_pipe_control(w, 0, kPcFlushEnable | kPcCsStall | kPcQwordWrite, r.sequence_address, r.sequence, true));
  } else {
    step(engine_flush_dw(w, r.engine, false));
    const uint32_t d[] = {kStoreDwordImm | kGgtt, lo32(r.sequence_address), hi32(r.sequence_address), r.sequence};
    step(put(w, d));
  }
  {
    const uint32_t d[] = {kUserInterrupt, kArbOnOff | 1u};
    step(put(w, d));
  }
  // The preemption busy-wait: held while the driver keeps the status page's preempt dword non-zero.
  if (r.preempt_busy_wait) {
    const uint32_t d[] = {kArbCheck, kSemaphoreWaitToken | kGgtt | kSemPollMode | kSemCompareEqual, 0u, lo32(r.preempt_address),
                          hi32(r.preempt_address), 0u};
    step(put(w, d));
  }
  {
    const uint32_t d[] = {kArbCheck, kNoop};
    step(put(w, d));
  }
  if (st == MemStatus::Ok && ((w.count() - start) & 1) != 0) {
    const uint32_t d[] = {kNoop};
    step(put(w, d));
  }
  return st;
}

// ---------------------------------------------------------------- indirect-context batch

MemStatus emit_indirect_context(IntelMemCommandWriter& w, const XeLpIndirectContext& c, uint32_t* bytes) {
  if (bytes == nullptr || !xelp_engine(c.engine, c.instance)) [[unlikely]] return MemStatus::BadArgument;
  if (c.register_state == 0 || (c.register_state & 3) != 0 || c.register_state >= (uint64_t{1} << 32)) [[unlikely]] return MemStatus::BadArgument;
  if ((w.count() & 15) != 0) [[unlikely]] return MemStatus::BadArgument;   // the batch starts on a 64-byte line
  const bool render = is_render(c.engine);
  uint32_t n = kLrmDwords + 2 * kLrrDwords + kLrmDwords + aux_invalidate_dwords();
  if (render) n += kLrmDwords + kLrrDwords + kLriOneDwords;
  n = (n + 15) & ~15u;
  if (!w.room(n)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint64_t start = w.count();
  XeLpRegisterAccess rel;
  rel.engine_relative = true;
  auto slot = [&](uint32_t dword) { return c.register_state + uint64_t{dword} * 4; };
  // 1. The context timestamp (Wa_16010904313): GPR0 <- saved value, then GPR0 -> CTX_TIMESTAMP twice.
  MemStatus st = emit_lrm(w, kGpr0, slot(kImageTimestamp), true, rel);
  if (st == MemStatus::Ok) st = emit_lrr(w, kGpr0, kCtxTimestamp, rel, rel);
  if (st == MemStatus::Ok) st = emit_lrr(w, kGpr0, kCtxTimestamp, rel, rel);
  // 2. CMD_BUF_CCTL (render).
  if (st == MemStatus::Ok && render) st = emit_lrm(w, kGpr0, slot(kImageCmdBufCctl), true, rel);
  if (st == MemStatus::Ok && render) st = emit_lrr(w, kGpr0, kCmdBufCctl, rel, rel);
  // 3. The scratch register back.
  if (st == MemStatus::Ok) st = emit_lrm(w, kGpr0, slot(kImageGpr0), true, rel);
  // 4. This engine's aux TLB.
  if (st == MemStatus::Ok) st = emit_aux_invalidate(w, c.engine, c.instance, true);
  // 5. Wa_18022495364 (render).
  if (st == MemStatus::Ok && render) st = emit_lri(w, kCsDebugMode2, kCsDebugMode2Value);
  // 6. Padding to whole 64-byte lines.
  if (st == MemStatus::Ok && !w.pad_to(16)) st = MemStatus::NoSpace;
  if (st != MemStatus::Ok) [[unlikely]] return st;
  *bytes = static_cast<uint32_t>((w.count() - start) * 4);
  return MemStatus::Ok;
}

MemStatus indirect_ctx_value(uint64_t address, uint32_t bytes, uint32_t* value) {
  if (value == nullptr || (address & 63) != 0 || address >= (uint64_t{1} << 32)) [[unlikely]] return MemStatus::BadArgument;
  if (bytes == 0 || (bytes & 63) != 0 || bytes / 64 > 63) [[unlikely]] return MemStatus::BadArgument;
  *value = static_cast<uint32_t>(address) | (bytes / 64);
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- watchdog

uint32_t watchdog_threshold_ms(WatchdogWorkload workload, uint32_t width, uint32_t height) {
  const uint64_t pixels = uint64_t{width} * height;
  constexpr uint64_t k1080p = 1920ull * 1080, k4k = 3840ull * 2160, k8k = 7680ull * 4320;
  if (workload == WatchdogWorkload::Decode) {
    if (pixels < k4k) return 10;
    if (pixels < k8k) return 20;
    return 60;
  }
  if (pixels < k1080p) return 50;
  if (pixels < k4k) return 100;
  if (pixels < k8k) return 500;
  return 2000;
}

MemStatus watchdog_counts(uint32_t ms, uint32_t counts_per_ms, uint32_t* counts) {
  uint32_t product = 0;
  if (counts == nullptr || counts_per_ms == 0 || __builtin_mul_overflow(ms, counts_per_ms, &product)) [[unlikely]] return MemStatus::BadArgument;
  *counts = product;
  return MemStatus::Ok;
}

MemStatus emit_watchdog_start(IntelMemCommandWriter& w, uint32_t engine_base, uint32_t threshold_counts) {
  if (engine_base == 0 || (engine_base & 0xFFFu) != 0 || engine_base >= kOffsetLimit) [[unlikely]] return MemStatus::BadArgument;
  const RegisterWrite writes[] = {{engine_base + kWatchdogControl, kWatchdogStop},
                                  {engine_base + kWatchdogThreshold, threshold_counts},
                                  {engine_base + kWatchdogControl, kWatchdogStart}};
  return emit_lri(w, ArrayView<const RegisterWrite>(writes, 3));
}

MemStatus emit_watchdog_stop(IntelMemCommandWriter& w, uint32_t engine_base) {
  if (engine_base == 0 || (engine_base & 0xFFFu) != 0 || engine_base >= kOffsetLimit) [[unlikely]] return MemStatus::BadArgument;
  return emit_lri(w, engine_base + kWatchdogControl, kWatchdogStop);
}

MemStatus emit_force_wakeup(IntelMemCommandWriter& w, EngineClass engine, XeLpMediaWell well, bool on) {
  if (engine != EngineClass::Video) [[unlikely]] return MemStatus::BadArgument;
  namespace fw = pkt::mi_force_wakeup;
  const Field control = well == XeLpMediaWell::Hevc ? fw::kHEVCPowerWellControl : fw::kMFXPowerWellControl;
  // The write-enable of a bit n of 15:0 is bit n + 16 of the mask field.
  const Field enable{control.dword, static_cast<uint8_t>(control.shift + 16), 1, false};
  uint32_t dwords[fw::kDwords] = {fw::kHeader, 0};
  ArrayView<uint32_t> view(dwords, fw::kDwords);
  if (!put_field(view, enable, 1) || !put_field(view, control, on ? 1 : 0)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(fw::kDwords)) [[unlikely]] return MemStatus::NoSpace;
  return w.emit(ArrayView<const uint32_t>(dwords, fw::kDwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus emit_decode_force_wakeup(IntelMemCommandWriter& w, EngineClass engine, XeLpDecodeCodec codec) {
  return emit_force_wakeup(w, engine, decode_codec_well(codec), true);
}

}  // namespace hardware::intel_xelp
