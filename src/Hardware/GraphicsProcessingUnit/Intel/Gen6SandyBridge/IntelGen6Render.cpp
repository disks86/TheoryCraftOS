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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Render.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Registers.hpp"

namespace hardware::intel_gen6 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {
constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr bool qword_address(uint64_t address) { return (address & 7u) == 0 && address < k4G; }
}  // namespace

// ---------------------------------------------------------------- numbers

uint16_t half_bits(float value) {
  const uint32_t f = float_bits(value);
  const uint32_t sign = (f >> 16) & 0x8000u;
  const uint32_t exponent = (f >> 23) & 0xFFu;
  uint32_t mantissa = f & 0x7FFFFFu;
  if (exponent == 0xFF) [[unlikely]]
    return static_cast<uint16_t>(sign | 0x7C00u | (mantissa != 0 ? 0x200u : 0u));   // infinity, or a quiet NaN
  const int32_t e = static_cast<int32_t>(exponent) - 127 + 15;
  if (e >= 31) return static_cast<uint16_t>(sign | 0x7C00u);                        // too large: infinity
  if (e <= 0) {
    // Subnormal half (or zero): shift the full mantissa (with its implicit one) right, rounding to nearest even.
    if (e < -10) return static_cast<uint16_t>(sign);
    mantissa |= 0x800000u;
    const uint32_t shift = static_cast<uint32_t>(14 - e);
    uint32_t half = mantissa >> shift;
    const uint32_t rest = mantissa & ((1u << shift) - 1u);
    const uint32_t halfway = 1u << (shift - 1u);
    half += (rest > halfway) | ((rest == halfway) & (half & 1u));
    return static_cast<uint16_t>(sign | half);
  }
  uint32_t half = (static_cast<uint32_t>(e) << 10) | (mantissa >> 13);
  const uint32_t rest = mantissa & 0x1FFFu;
  half += (rest > 0x1000u) | ((rest == 0x1000u) & (half & 1u));   // a carry into the exponent is the correct rounding (up to infinity)
  return static_cast<uint16_t>(sign | half);
}

int32_t round_clamped(float value, float low, float high) {
  if (!(value >= low)) value = low;   // also NaN
  if (value > high) value = high;
  // In double: value + 0.5 in float rounds up for values of 2^23 and more (16777215 + 0.5 becomes 16777216).
  const double v = value;
  const double shifted = v < 0.0 ? v - 0.5 : v + 0.5;
  int64_t r = static_cast<int64_t>(shifted);
  // Rounding must not leave the range when a bound is not a whole number.
  r -= static_cast<double>(r) > static_cast<double>(high);
  r += static_cast<double>(r) < static_cast<double>(low);
  return static_cast<int32_t>(r);
}

// ---------------------------------------------------------------- Packet

Packet::Packet(uint32_t dwords) : size_(dwords) {
  if (dwords == 0 || dwords > kMaxDwords) [[unlikely]] {
    size_ = 0;
    ok_ = false;
  }
}

Packet Packet::command(uint32_t header, uint32_t dwords, uint32_t bias) {
  Packet p(dwords);
  if (p.ok_ && dwords >= bias && dwords - bias <= 0xFFu) p.dwords_[0] = (header & ~0xFFu) | (dwords - bias);
  else p.ok_ = false;
  return p;
}

Packet Packet::structure(uint32_t dwords) { return Packet(dwords); }

bool Packet::place(uint32_t index, uint32_t mask, uint32_t bits) {
  if (index >= size_ || (dwords_[index] & mask) != 0) [[unlikely]] {   // out of the packet, or a field written twice
    ok_ = false;
    return false;
  }
  dwords_[index] |= bits & mask;
  return true;
}

bool Packet::set(cmd::Field field, uint64_t value, uint32_t base) {
  if (!field.fits(value)) [[unlikely]] {
    ok_ = false;
    return false;
  }
  if (value == 0) return base + field.dword < size_ || (ok_ = false);
  return place(base + field.dword, field.mask(), field.place(static_cast<uint32_t>(value)));
}

bool Packet::set_signed(cmd::Field field, int64_t value, uint32_t base) {
  const int64_t low = field.bits >= 32 ? INT32_MIN : -(int64_t{1} << (field.bits - 1));
  const int64_t high = field.bits >= 32 ? INT32_MAX : (int64_t{1} << (field.bits - 1)) - 1;
  if (value < low || value > high) [[unlikely]] {
    ok_ = false;
    return false;
  }
  const uint32_t raw = static_cast<uint32_t>(value) & (field.bits >= 32 ? 0xFFFFFFFFu : ((1u << field.bits) - 1u));
  if (raw == 0) return base + field.dword < size_ || (ok_ = false);
  return place(base + field.dword, field.mask(), raw << field.shift);
}

bool Packet::set_offset(cmd::Field field, uint64_t value, uint32_t base) {
  const uint64_t low_bits = (uint64_t{1} << field.shift) - 1u;
  if (value >= k4G || (value & low_bits) != 0 || (static_cast<uint32_t>(value) & ~field.mask()) != 0) [[unlikely]] {
    ok_ = false;
    return false;
  }
  if (value == 0) return base + field.dword < size_ || (ok_ = false);
  return place(base + field.dword, field.mask(), static_cast<uint32_t>(value));
}

bool Packet::set_float(cmd::Field field, float value, uint32_t base) {
  if (field.bits != 32 || field.shift != 0) [[unlikely]] {
    ok_ = false;
    return false;
  }
  const uint32_t bits = float_bits(value);
  if (bits == 0) return base + field.dword < size_ || (ok_ = false);
  return place(base + field.dword, 0xFFFFFFFFu, bits);
}

bool Packet::set_dword(uint32_t index, uint32_t value) {
  if (index >= size_) [[unlikely]] {
    ok_ = false;
    return false;
  }
  dwords_[index] = value;
  return true;
}

MemStatus Packet::emit(IntelMemCommandWriter& w) const {
  if (!ok_) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(size_)) [[unlikely]] return MemStatus::NoSpace;
  return w.emit(dwords()) ? MemStatus::Ok : MemStatus::NoSpace;
}

bool Packet::copy_to(ArrayView<uint32_t> out) const {
  if (!ok_ || out.size() != size_) [[unlikely]] return false;
  return out.copy_from(dwords());
}

// ---------------------------------------------------------------- StateBuffer

StateBuffer::StateBuffer(ArrayView<uint32_t> space)
    : space_(space.at_most(kStateBufferMaxBytes / 4u)), capacity_(static_cast<uint32_t>(space_.size() * 4u)) {}

Optional<uint32_t> StateBuffer::allocate(uint32_t dwords, uint32_t alignment) {
  if (dwords == 0 || alignment < 4 || alignment > 4096 || (alignment & (alignment - 1u)) != 0) [[unlikely]] return {};
  const uint32_t start = (used_ + alignment - 1u) & ~(alignment - 1u);   // used_ <= 64 KiB: no wrap
  if (start > capacity_ || dwords > (capacity_ - start) / 4u) [[unlikely]] return {};
  // Padding between objects is zeroed too, so the buffer holds no stale words of an earlier batch.
  space_.subview(used_ / 4u, (start - used_) / 4u + dwords).fill(0u);
  used_ = start + dwords * 4u;
  return start;
}

Optional<uint32_t> StateBuffer::write(const Packet& structure, uint32_t alignment) {
  if (!structure.ok()) [[unlikely]] return {};
  Optional<uint32_t> at_offset = allocate(structure.size(), alignment);
  if (!at_offset) [[unlikely]] return {};
  if (!structure.copy_to(at(*at_offset, structure.size()))) [[unlikely]] return {};
  return at_offset;
}

ArrayView<uint32_t> StateBuffer::at(uint32_t offset, uint32_t dwords) const {
  ArrayView<uint32_t> out;
  if ((offset & 3u) != 0 || !space_.try_subview(offset / 4u, dwords, &out)) [[unlikely]] return {};
  return out;
}

// ---------------------------------------------------------------- RenderBatch

RenderBatch::RenderBatch(ArrayView<uint32_t> space) : space_(space.at_most(kCommandBufferMaxBytes / 4u)) {
  constexpr uint32_t kReserve = kCommandReserveBytes / 4u;
  if (space_.size() > kReserve) writer_ = IntelMemCommandWriter(space_.first(space_.size() - kReserve));
}

MemStatus RenderBatch::end() {
  if (ended_) return MemStatus::Ok;
  if (space_.size() <= kCommandReserveBytes / 4u) [[unlikely]] return MemStatus::NotReady;
  if (!writer_.ok()) [[unlikely]] return MemStatus::NoSpace;
  uint32_t n = static_cast<uint32_t>(writer_.count());
  space_[n++] = mi::kBatchBufferEnd;   // the reserve holds it and the padding MI_NOOP
  if ((n & 1u) != 0) space_[n++] = mi::kNoop;
  length_ = n;
  ended_ = true;
  return MemStatus::Ok;
}

ArrayView<const uint32_t> RenderBatch::finished() const {
  if (!ended_) return {};
  return space_.first(length_);
}

// ---------------------------------------------------------------- STATE_BASE_ADDRESS

bool base_addresses_valid(const BaseAddresses& b) {
  const uint64_t all = b.general | b.surface | b.dynamic | b.indirect | b.instruction;
  const bool below = b.general < k4G && b.surface < k4G && b.dynamic < k4G && b.indirect < k4G && b.instruction < k4G;
  return below && (all & 0xFFFu) == 0;
}

namespace {

Packet state_base_address(const BaseAddresses& b) {
  namespace s = cmd::state_base_address;
  Packet p = Packet::command(s::kHeader, s::kDwords);
  p.set_offset(s::kGeneralStateBaseAddress, b.general);
  p.set(s::kGeneralStateBaseAddressModifyEnable, 1);
  p.set_offset(s::kSurfaceStateBaseAddress, b.surface);
  p.set(s::kSurfaceStateBaseAddressModifyEnable, 1);
  p.set_offset(s::kDynamicStateBaseAddress, b.dynamic);
  p.set(s::kDynamicStateBaseAddressModifyEnable, 1);
  p.set_offset(s::kIndirectObjectBaseAddress, b.indirect);
  p.set(s::kIndirectObjectBaseAddressModifyEnable, 1);
  p.set_offset(s::kInstructionBaseAddress, b.instruction);
  p.set(s::kInstructionBaseAddressModifyEnable, 1);
  p.set(s::kGeneralStateAccessUpperBoundModifyEnable, 1);
  p.set_offset(s::kDynamicStateAccessUpperBound, kDynamicStateUpperBound);
  p.set(s::kDynamicStateAccessUpperBoundModifyEnable, 1);
  p.set(s::kIndirectObjectAccessUpperBoundModifyEnable, 1);
  p.set(s::kInstructionAccessUpperBoundModifyEnable, 1);
  return p;
}

constexpr uint32_t kStateInvalidates =
    pc::kInstructionCacheInvalidate | pc::kTextureCacheInvalidate | pc::kConstantCacheInvalidate | pc::kStateCacheInvalidate;

}  // namespace

MemStatus emit_state_base_address(IntelMemCommandWriter& w, const BaseAddresses& bases) {
  if (!base_addresses_valid(bases)) [[unlikely]] return MemStatus::BadArgument;
  return state_base_address(bases).emit(w);
}

MemStatus emit_state_base_address_bracketed(IntelMemCommandWriter& w, const BaseAddresses& bases, uint64_t scratch) {
  if (!base_addresses_valid(bases) || !qword_address(scratch)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(kBracketedBaseAddressDwords)) [[unlikely]] return MemStatus::NoSpace;
  PipeControl sync;
  sync.flags = pc::kRenderTargetCacheFlush | pc::kDepthCacheFlush | pc::kCsStall | pc::kWriteImmediate;
  sync.address = scratch;
  PipeControl invalidate;
  invalidate.flags = kStateInvalidates;
  MemStatus st = emit_pipe_control_with_preamble(w, sync, scratch);
  if (st == MemStatus::Ok) st = state_base_address(bases).emit(w);
  if (st == MemStatus::Ok) st = emit_pipe_control(w, invalidate);
  return st;
}

MemStatus emit_batch_setup(IntelMemCommandWriter& w, const BaseAddresses& bases, uint64_t scratch) {
  if (!base_addresses_valid(bases) || !qword_address(scratch)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(kBatchSetupDwords)) [[unlikely]] return MemStatus::NoSpace;
  PipeControl flush;
  flush.flags = pc::kRenderTargetCacheFlush | pc::kDepthCacheFlush | pc::kCsStall;
  PipeControl invalidate;
  invalidate.flags = kStateInvalidates;
  const uint32_t fixed[] = {
      cmd::pipeline_select::kHeader | cmd::pipeline_select::kPipelineSelection_X3d,
      cmd::state_sip::kHeader, 0,
      cmd::x3dstate_aa_line_parameters::kHeader, 0, 0,
      cmd::x3dstate_poly_stipple_offset::kHeader, 0,
  };
  MemStatus st = emit_pipe_control_with_preamble(w, flush, scratch);
  if (st == MemStatus::Ok) st = emit_pipe_control(w, invalidate);
  if (st == MemStatus::Ok && !w.emit(ArrayView<const uint32_t>(fixed))) [[unlikely]] st = MemStatus::NoSpace;
  if (st == MemStatus::Ok) st = emit_state_base_address_bracketed(w, bases, scratch);
  return st;
}

// ---------------------------------------------------------------- URB

MemStatus compute_urb(const TierLimits& limits, const UrbRequest& r, UrbConfig* out) {
  const bool sizes_ok = r.vs_size >= 1 && r.vs_size <= kUrbMaxEntrySize && (!r.gs_active || (r.gs_size >= 1 && r.gs_size <= kUrbMaxEntrySize));
  if (!sizes_ok || out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t share = r.gs_active ? limits.urb_bytes / 2u : limits.urb_bytes;
  uint32_t vs = share / (r.vs_size * kUrbUnitBytes);
  uint32_t gs = r.gs_active ? share / (r.gs_size * kUrbUnitBytes) : 0u;
  vs = (vs < kUrbMaxEntries ? vs : kUrbMaxEntries) & ~3u;
  gs = (gs < kUrbMaxEntries ? gs : kUrbMaxEntries) & ~3u;
  if (vs < kUrbMinVsEntries) [[unlikely]] return MemStatus::BadArgument;
  out->vs_entries = vs;
  out->vs_size = r.vs_size;
  out->gs_entries = gs;
  out->gs_size = r.gs_active ? r.gs_size : 1u;
  return MemStatus::Ok;
}

bool UrbState::needs_emit(const UrbConfig& c) const {
  // The counts follow from the sizes and the GS presence (compute_urb), so comparing the whole allocation is the rule of 11.5.
  return !emitted_ || !(c == last_);
}

uint32_t UrbState::dwords(const UrbConfig& c) const {
  const bool flush = emitted_ && last_.gs_entries != 0 && c.gs_entries == 0;
  return kUrbDwords + (flush ? kFlushDwords : 0u);
}

MemStatus UrbState::emit(IntelMemCommandWriter& w, const UrbConfig& c, uint64_t scratch) {
  namespace u = cmd::x3dstate_urb;
  const bool sizes_ok = c.vs_size >= 1 && c.vs_size <= kUrbMaxEntrySize && c.gs_size >= 1 && c.gs_size <= kUrbMaxEntrySize;
  const bool counts_ok = c.vs_entries >= kUrbMinVsEntries && c.vs_entries <= kUrbMaxEntries && (c.vs_entries & 3u) == 0 &&
                         c.gs_entries <= kUrbMaxEntries && (c.gs_entries & 3u) == 0;
  const bool flush = emitted_ && last_.gs_entries != 0 && c.gs_entries == 0;
  if (!sizes_ok || !counts_ok || (flush && !qword_address(scratch))) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(u::kHeader, u::kDwords);
  p.set(u::kVsNumberOfUrbEntries, c.vs_entries);
  p.set(u::kVsUrbEntryAllocationSize, c.vs_size - 1u);
  p.set(u::kGsNumberOfUrbEntries, c.gs_entries);
  p.set(u::kGsUrbEntryAllocationSize, c.gs_size - 1u);
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(dwords(c))) [[unlikely]] return MemStatus::NoSpace;
  MemStatus st = p.emit(w);
  if (st == MemStatus::Ok && flush) {
    // 11.5 step 5 as an end-of-pipe sync followed by the invalidates (rule 6 keeps them apart).
    PipeControl sync;
    sync.flags = pc::kRenderTargetCacheFlush | pc::kDepthCacheFlush | pc::kDataCacheFlush | pc::kCsStall | pc::kWriteImmediate;
    sync.address = scratch;
    PipeControl invalidate;
    invalidate.flags = pc::kInstructionCacheInvalidate | pc::kConstantCacheInvalidate | pc::kVfCacheInvalidate | pc::kTextureCacheInvalidate;
    st = emit_pipe_control_with_preamble(w, sync, scratch);
    if (st == MemStatus::Ok) st = emit_pipe_control(w, invalidate);
  }
  if (st == MemStatus::Ok) {
    last_ = c;
    emitted_ = true;
  }
  return st;
}

// ---------------------------------------------------------------- queries

MemStatus emit_depth_count(IntelMemCommandWriter& w, uint64_t address, uint64_t scratch) {
  if (!qword_address(address) || !qword_address(scratch)) [[unlikely]] return MemStatus::BadArgument;
  PipeControl count;
  count.flags = pc::kDepthStall | pc::kWriteDepthCount;
  count.address = address;
  return emit_pipe_control_with_preamble(w, count, scratch);
}

MemStatus emit_timestamp(IntelMemCommandWriter& w, uint64_t address) {
  if (!qword_address(address)) [[unlikely]] return MemStatus::BadArgument;
  PipeControl stamp;
  stamp.flags = pc::kWriteTimestamp;
  stamp.address = address;
  return emit_pipe_control(w, stamp);
}

uint32_t counter_register(Counter counter) {
  constexpr uint32_t kRegisters[kCounterCount] = {
      reg::kIaVerticesCount, reg::kIaPrimitivesCount, reg::kVsInvocationCount, reg::kGsInvocationCount, reg::kGsPrimitivesCount,
      reg::kClInvocationCount, reg::kClPrimitivesCount, reg::kPsInvocationCount, reg::kPsDepthCount, reg::kSoNumPrimsWritten,
      reg::kSoPrimStorageNeeded,
  };
  return kRegisters[static_cast<uint32_t>(counter) % kCounterCount];
}

MemStatus emit_counter_snapshots(IntelMemCommandWriter& w, ArrayView<const Counter> counters, uint64_t address) {
  if (counters.empty() || counters.size() > kCounterCount || !qword_address(address) ||
      address + 8u * counters.size() > k4G) [[unlikely]]
    return MemStatus::BadArgument;
  for (Counter c : counters)
    if (static_cast<uint32_t>(c) >= kCounterCount) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(4u + 6u * counters.size())) [[unlikely]] return MemStatus::NoSpace;
  PipeControl drain;
  drain.flags = pc::kCsStall | pc::kStallAtPixelScoreboard;
  MemStatus st = emit_pipe_control(w, drain);
  uint64_t at = address;
  for (Counter c : counters) {
    const uint32_t r = counter_register(c);
    const uint32_t store[6] = {mi::kStoreRegisterMem | mi::kStoreRegisterMemGgtt, r, static_cast<uint32_t>(at),
                               mi::kStoreRegisterMem | mi::kStoreRegisterMemGgtt, r + 4u, static_cast<uint32_t>(at + 4u)};
    if (st == MemStatus::Ok && !w.emit(ArrayView<const uint32_t>(store))) [[unlikely]] st = MemStatus::NoSpace;
    at += 8u;
  }
  return st;
}

MemStatus emit_counter_snapshot(IntelMemCommandWriter& w, Counter counter, uint64_t address) {
  const Counter one[1] = {counter};
  return emit_counter_snapshots(w, ArrayView<const Counter>(one), address);
}

}  // namespace hardware::intel_gen6
