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

// The render batch of Sandy Bridge (docs/Hardware/Intel/Gen6SandyBridge.md sections 11.1 to 11.3, 11.5 and 11.10):
//
//  - `Packet`: a command or indirect structure assembled field by field from the generated tables (IntelGen6CommandTables.hpp,
//    IntelGen6StateTables.hpp); a value that does not fit its field, or an offset that is not aligned to it, spoils the packet and
//    nothing of it is written;
//  - `StateBuffer`: the per-batch buffer of indirect state (11.1: at most 64 KiB, every object at its alignment of the 11.1 table,
//    offsets from the surface and dynamic state bases);
//  - `RenderBatch`: a command buffer (at most 256 KiB) that keeps 16 bytes in reserve for MI_BATCH_BUFFER_END and its padding;
//  - STATE_BASE_ADDRESS with the values of 11.1 and its bracketing of 11.3, the context set-up at the start of a batch (11.2), and
//    which state must be emitted again (`DrawDirty`: 11.3 step 4, 11.4, 11.11);
//  - URB allocation and its GS-off flush (11.5);
//  - queries (11.10): occlusion, timestamp and counter snapshots, and the arithmetic of their results.
//
// Every emitter checks its arguments and the writer's room first: on failure nothing is written (NoSpace for a full writer,
// BadArgument for an argument against the document).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_gen6 {

// ---------------------------------------------------------------- packets

// The raw bits of a float, as the float fields of the tables hold them.
constexpr uint32_t float_bits(float value) { return __builtin_bit_cast(uint32_t, value); }
// IEEE half precision, rounded to nearest even (border colours, 11.4). NaN stays a quiet NaN, overflow becomes infinity.
uint16_t half_bits(float value);
// Round to nearest (ties away from zero) after clamping to [low, high]; NaN gives `low`. For the fixed-point fields of the tables.
int32_t round_clamped(float value, float low, float high);

class Packet {
 public:
  static constexpr uint32_t kMaxDwords = 140;   // 3DSTATE_VERTEX_BUFFERS with 33 buffers is 133

  // A command: dword 0 is `header` with its length field (bits 7:0) replaced by `dwords - bias`.
  static Packet command(uint32_t header, uint32_t dwords, uint32_t bias = 2);
  // An indirect structure of `dwords` dwords, all zero.
  static Packet structure(uint32_t dwords);

  // An unsigned value placed in a field of dword `base + field.dword`.
  bool set(cmd::Field field, uint64_t value, uint32_t base = 0);
  // A signed value in two's complement, which must fit the field's width.
  bool set_signed(cmd::Field field, int64_t value, uint32_t base = 0);
  // An offset or address field that keeps the value's own bits (the low `field.shift` bits must be zero, the value below 4 GiB).
  bool set_offset(cmd::Field field, uint64_t value, uint32_t base = 0);
  bool set_float(cmd::Field field, float value, uint32_t base = 0);
  // A whole dword (raw data: stipple rows, embedded structures).
  bool set_dword(uint32_t index, uint32_t value);
  // A field that is set only when `condition`.
  bool set_if(bool condition, cmd::Field field, uint64_t value = 1, uint32_t base = 0) { return !condition || set(field, value, base); }
  void spoil() { ok_ = false; }

  bool ok() const { return ok_; }
  uint32_t size() const { return size_; }
  uint32_t operator[](uint32_t index) const { return index < size_ ? dwords_[index] : 0; }
  ArrayView<const uint32_t> dwords() const { return ArrayView<const uint32_t>(dwords_, size_); }

  // Writes the packet: BadArgument if a field was refused, NoSpace if the writer is short (nothing written either way).
  [[nodiscard]] intel_mem::MemStatus emit(intel_mem::IntelMemCommandWriter& w) const;
  // Copies a structure packet into `out` (exactly its size).
  [[nodiscard]] bool copy_to(ArrayView<uint32_t> out) const;

 private:
  explicit Packet(uint32_t dwords);
  bool place(uint32_t index, uint32_t mask, uint32_t bits);

  uint32_t dwords_[kMaxDwords] = {};
  uint32_t size_ = 0;
  bool ok_ = true;
};

// ---------------------------------------------------------------- the state buffer (11.1)

namespace align {
inline constexpr uint32_t kSurfaceState = 32, kBindingTable = 32, kSampler = 32, kBorderColor = 32, kViewport = 32;
inline constexpr uint32_t kBlend = 64, kColorCalc = 64, kDepthStencil = 64, kScissor = 64, kConstants = 32, kKernel = 64;
}  // namespace align

inline constexpr uint32_t kStateBufferInitialBytes = 16u << 10;
inline constexpr uint32_t kStateBufferMaxBytes = 64u << 10;

// Indirect state of one batch: a bump allocator over `space`, written afresh for every batch (nothing in it survives a batch). Offsets
// are bytes from the start of the buffer, which the surface and dynamic state bases point at. Not shared between threads: a batch is
// built by one thread.
class StateBuffer {
 public:
  StateBuffer() = default;
  // At most kStateBufferMaxBytes of `space` are used.
  explicit StateBuffer(ArrayView<uint32_t> space);

  // `dwords` zeroed dwords at `alignment` (a power of two, 4 to 4096). Empty when the buffer is full.
  [[nodiscard]] Optional<uint32_t> allocate(uint32_t dwords, uint32_t alignment);
  // Allocates and copies a structure packet. Empty when full or the packet was refused.
  [[nodiscard]] Optional<uint32_t> write(const Packet& structure, uint32_t alignment);
  // The dwords of an allocation (empty view when out of range).
  ArrayView<uint32_t> at(uint32_t offset, uint32_t dwords) const;
  ArrayView<const uint32_t> used() const { return ArrayView<const uint32_t>(space_.data(), used_ / 4u); }
  uint32_t used_bytes() const { return used_; }
  uint32_t capacity_bytes() const { return capacity_; }
  void reset() { used_ = 0; }
  // For writers of several objects that must all fit: take a mark first, roll back to it when a later allocation fails.
  uint32_t mark() const { return used_; }
  void rollback(uint32_t mark) {
    if (mark <= used_) used_ = mark;
  }

 private:
  ArrayView<uint32_t> space_;
  uint32_t capacity_ = 0;
  uint32_t used_ = 0;
};

// ---------------------------------------------------------------- the command buffer (11.1)

inline constexpr uint32_t kCommandBufferInitialBytes = 20u << 10;
inline constexpr uint32_t kCommandBufferMaxBytes = 256u << 10;
inline constexpr uint32_t kCommandReserveBytes = 16;

// A command buffer whose writer stops 16 bytes before the end, so that end() always has room for MI_BATCH_BUFFER_END and the MI_NOOP
// that pads the batch to a quadword (10.3).
class RenderBatch {
 public:
  RenderBatch() = default;
  // `space` must hold more than the reserve; at most kCommandBufferMaxBytes are used.
  explicit RenderBatch(ArrayView<uint32_t> space);
  intel_mem::IntelMemCommandWriter& commands() { return writer_; }
  // Ends the batch. NoSpace if the writer failed earlier (the batch is then incomplete and must not run), NotReady without space.
  [[nodiscard]] intel_mem::MemStatus end();
  bool ended() const { return ended_; }
  // The finished batch (empty before end()).
  ArrayView<const uint32_t> finished() const;

 private:
  ArrayView<uint32_t> space_;
  intel_mem::IntelMemCommandWriter writer_;
  uint32_t length_ = 0;
  bool ended_ = false;
};

// ---------------------------------------------------------------- STATE_BASE_ADDRESS (11.1, 11.3)

// The bases of 11.1 as GPU addresses of the address space the batch runs in: general state 0 (scratch pointers are full addresses),
// surface and dynamic state the state buffer, indirect object 0 (media only), instruction the shader kernel buffer. Each 4 KiB aligned
// and below 4 GiB.
struct BaseAddresses {
  uint64_t general = 0;
  uint64_t surface = 0;
  uint64_t dynamic = 0;
  uint64_t indirect = 0;
  uint64_t instruction = 0;
};
inline constexpr uint32_t kDynamicStateUpperBound = 0xFFFFF000u;

[[nodiscard]] bool base_addresses_valid(const BaseAddresses& bases);
// STATE_BASE_ADDRESS alone: every modify-enable bit set, the dynamic state upper bound 0xFFFFF000, the others 0 (no bound).
inline constexpr uint32_t kStateBaseAddressDwords = 10;
[[nodiscard]] intel_mem::MemStatus emit_state_base_address(intel_mem::IntelMemCommandWriter& w, const BaseAddresses& bases);
// 11.3: the end-of-pipe sync (preamble, PIPE_CONTROL render-target and depth cache flush, CS stall, write immediate 0 to `scratch`),
// STATE_BASE_ADDRESS, PIPE_CONTROL instruction, texture, constant and state cache invalidate. `scratch`: an 8-byte aligned GGTT address.
inline constexpr uint32_t kBracketedBaseAddressDwords = kPreambleDwords + 4 + kStateBaseAddressDwords + 4;
[[nodiscard]] intel_mem::MemStatus emit_state_base_address_bracketed(intel_mem::IntelMemCommandWriter& w, const BaseAddresses& bases,
                                                                     uint64_t scratch);
// 11.2: the set-up at the start of a render batch: preamble and PIPE_CONTROL(render-target flush, depth flush, CS stall), PIPE_CONTROL
// (texture, constant, state, instruction invalidate), PIPELINE_SELECT 3D, STATE_SIP 0, 3DSTATE_AA_LINE_PARAMETERS zero,
// 3DSTATE_POLY_STIPPLE_OFFSET zero, then the bracketed STATE_BASE_ADDRESS.
inline constexpr uint32_t kBatchSetupDwords = kPreambleDwords + 4 + 4 + 1 + 2 + 3 + 2 + kBracketedBaseAddressDwords;
[[nodiscard]] intel_mem::MemStatus emit_batch_setup(intel_mem::IntelMemCommandWriter& w, const BaseAddresses& bases, uint64_t scratch);

// ---------------------------------------------------------------- what must be emitted again (11.3, 11.4, 11.11)

// The items of the 11.4 order, one bit each.
enum DrawItem : uint32_t {
  kItemVfStatistics = 1u << 0,
  kItemViewports = 1u << 1,
  kItemUrb = 1u << 2,
  kItemCcState = 1u << 3,          // blend, colour calculator, depth/stencil pointers
  kItemBindingTables = 1u << 4,
  kItemSamplers = 1u << 5,
  kItemMultisample = 1u << 6,
  kItemSvbi = 1u << 7,
  kItemClip = 1u << 8,
  kItemVs = 1u << 9,
  kItemGs = 1u << 10,
  kItemSf = 1u << 11,
  kItemWm = 1u << 12,
  kItemScissor = 1u << 13,
  kItemDepth = 1u << 14,
  kItemStipple = 1u << 15,
  kItemDrawingRectangle = 1u << 16,
  kItemVertexInput = 1u << 17,
  kItemAll = (1u << 18) - 1u,
};
// 11.3 step 4: the pointers whose addresses the hardware resolved against the old bases.
inline constexpr uint32_t kItemsAfterBaseAddress = kItemCcState | kItemBindingTables | kItemSamplers | kItemViewports | kItemScissor;

// Which items are stale in the current batch. Owned by the one thread building the batch.
class DrawDirty {
 public:
  void start_batch() { stale_ = kItemAll; }                    // everything, at the start of a batch
  void after_base_address() { stale_ |= kItemsAfterBaseAddress; }
  void after_3d_blit() { stale_ = kItemAll; }                  // 11.11: all pipeline state is stale after a clear or blit
  void changed(uint32_t items) { stale_ |= items & kItemAll; }
  void emitted(uint32_t items) { stale_ &= ~items; }
  bool stale(uint32_t item) const { return (stale_ & item) != 0; }
  uint32_t bits() const { return stale_; }

 private:
  uint32_t stale_ = kItemAll;
};

// ---------------------------------------------------------------- URB (11.5)

inline constexpr uint32_t kUrbUnitBytes = 128;      // 8 vec4 slots
inline constexpr uint32_t kUrbMaxEntrySize = 5;     // units
inline constexpr uint32_t kUrbMaxEntries = 256;
inline constexpr uint32_t kUrbMinVsEntries = 24;

struct UrbRequest {
  uint32_t vs_size = 1;     // 128-byte units of one VS output vertex, 1 to 5
  uint32_t gs_size = 1;     // likewise for the GS output (used when gs_active)
  bool gs_active = false;   // a user or driver-supplied GS is bound
};
struct UrbConfig {
  uint32_t vs_entries = 0, vs_size = 1;
  uint32_t gs_entries = 0, gs_size = 1;
  bool operator==(const UrbConfig& o) const {
    return vs_entries == o.vs_entries && vs_size == o.vs_size && gs_entries == o.gs_entries && gs_size == o.gs_size;
  }
};
// Steps 1 to 3: half of the URB each when a GS is active, otherwise all for the VS; counts clamped to 256 and rounded down to a
// multiple of 4. BadArgument for sizes outside 1 to 5 or a VS count below 24.
[[nodiscard]] intel_mem::MemStatus compute_urb(const TierLimits& limits, const UrbRequest& request, UrbConfig* out);

// 3DSTATE_URB in one context, with the workaround of step 5: when the previous allocation had a GS section and the new one has none, the
// full flush follows (an end-of-pipe sync with render-target, depth and data-cache flush, CS stall and a write to `scratch`, then a
// PIPE_CONTROL with instruction, constant, VF and texture cache invalidate). Owned by the thread building the context's batches.
class UrbState {
 public:
  static constexpr uint32_t kUrbDwords = 3;
  static constexpr uint32_t kFlushDwords = kPreambleDwords + 4 + 4;

  // Whether 3DSTATE_URB must be emitted for `config`: never emitted in this context, or a size or the presence of a GS changed.
  bool needs_emit(const UrbConfig& config) const;
  // The dwords emit() writes for `config` (with or without the flush).
  uint32_t dwords(const UrbConfig& config) const;
  [[nodiscard]] intel_mem::MemStatus emit(intel_mem::IntelMemCommandWriter& w, const UrbConfig& config, uint64_t scratch);
  // A new context starts with no allocation (and a context-image reset loses it).
  void reset() { emitted_ = false; }
  bool emitted() const { return emitted_; }
  const UrbConfig& last() const { return last_; }

 private:
  UrbConfig last_;
  bool emitted_ = false;
};

// ---------------------------------------------------------------- queries (11.10)

// Occlusion: PIPE_CONTROL write-PS-depth-count with depth stall (with the preamble that a depth stall needs, rule 1) to `address`
// (8-byte aligned GGTT address). At begin and end; the result is end - begin.
inline constexpr uint32_t kDepthCountDwords = kPreambleDwords + 4;
[[nodiscard]] intel_mem::MemStatus emit_depth_count(intel_mem::IntelMemCommandWriter& w, uint64_t address, uint64_t scratch);
// Timestamp: PIPE_CONTROL write-timestamp to `address`.
inline constexpr uint32_t kTimestampDwords = 4;
[[nodiscard]] intel_mem::MemStatus emit_timestamp(intel_mem::IntelMemCommandWriter& w, uint64_t address);

// The counters of 11.10 that MI_STORE_REGISTER_MEM samples (the 64-bit statistics registers and the stream-output counters).
enum class Counter : uint8_t {
  IaVertices, IaPrimitives, VsInvocations, GsInvocations, GsPrimitives, ClInvocations, ClPrimitives, PsInvocations, PsDepth,
  SoPrimitivesWritten, SoPrimitiveStorageNeeded,
};
inline constexpr uint32_t kCounterCount = 11;
uint32_t counter_register(Counter counter);
// PIPE_CONTROL(CS stall, stall at pixel scoreboard) so that the pipeline drained, then two MI_STORE_REGISTER_MEM (low dword to
// `address`, high to `address + 4`) with the GGTT bit. `address`: 8-byte aligned, below 4 GiB.
inline constexpr uint32_t kCounterSnapshotDwords = 4 + 3 + 3;
[[nodiscard]] intel_mem::MemStatus emit_counter_snapshot(intel_mem::IntelMemCommandWriter& w, Counter counter, uint64_t address);
// Several counters after one drain: 4 + 6 dwords per counter, stored at `address + 8 * i`.
[[nodiscard]] intel_mem::MemStatus emit_counter_snapshots(intel_mem::IntelMemCommandWriter& w, ArrayView<const Counter> counters,
                                                          uint64_t address);

// Results: a 64-bit counter difference, and a timestamp difference with the 36-bit wrap, in nanoseconds (80 ns per tick).
constexpr uint64_t counter_delta(uint64_t begin, uint64_t end) { return end - begin; }
constexpr uint64_t timestamp_ticks(uint64_t begin, uint64_t end) { return (end - begin) & ((uint64_t{1} << kTimestampBits) - 1u); }
constexpr uint64_t timestamp_delta_ns(uint64_t begin, uint64_t end) { return timestamp_ticks(begin, end) * kTimestampNs; }
// A raw post-sync timestamp (36 significant bits) in nanoseconds.
constexpr uint64_t timestamp_ns(uint64_t raw) { return (raw & ((uint64_t{1} << kTimestampBits) - 1u)) * kTimestampNs; }

}  // namespace hardware::intel_gen6
