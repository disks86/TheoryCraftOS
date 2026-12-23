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

// The front-end command stream of the GC cores (GCSeries.md section 10): the encoding of every command, a writer that builds streams into a
// word view without ever running past it, and the validator the Linux driver runs on user streams of cores whose MMU does not isolate
// processes (MMUv1).
//
// A stream is 32-bit little-endian words; every command starts with a header whose bits 31:27 are the opcode and fills a whole number of
// 64-bit slots. The writer pads with a zero word where a command has an odd length, and marks itself failed (ok() false, nothing more
// written) when a command does not fit or a field is out of its range; callers check ok() once at the end.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::viv_gc {

namespace cmd {

enum class Opcode : uint8_t {
  LoadState = 0x01,
  End = 0x02,
  Nop = 0x03,
  Draw2d = 0x04,
  DrawPrimitives = 0x05,
  DrawIndexedPrimitives = 0x06,
  Wait = 0x07,
  Link = 0x08,
  Stall = 0x09,
  Call = 0x0A,
  Return = 0x0B,
  DrawInstanced = 0x0C,
  ChipSelect = 0x0D,
  WaitFence = 0x0F,
  DrawIndirect = 0x10,
  ComputeIndirect = 0x11,
  SnapPages = 0x13,
  MultiChannel = 0x16,   // the multi-channel FE's command (sub-opcode in bits 25:16)
};

constexpr uint32_t header(Opcode op) { return uint32_t(op) << 27; }
constexpr Opcode opcode_of(uint32_t header_word) { return static_cast<Opcode>(header_word >> 27); }

inline constexpr uint32_t kNopWord = header(Opcode::Nop);         // 0x18000000
inline constexpr uint32_t kMaxLoadStateCount = 1023;
inline constexpr uint32_t kLoadStateFixp = 1u << 26;
inline constexpr uint32_t kEndEventEnable = 1u << 8;
inline constexpr uint32_t kWaitFenceGreaterOrEqual = 2u << 16;    // WAIT_FENCE UNK16 = 2: the only mode in use
inline constexpr uint32_t kSnapPagesAll = 0x1F;
inline constexpr uint32_t kChipSelectAll = 0xFFFF;

// Primitive types of the draw commands.
enum class Primitive : uint8_t { Points = 1, Lines = 2, LineStrip = 3, Triangles = 4, TriangleStrip = 5, TriangleFan = 6, LineLoop = 7, Quads = 8 };

// Synchronisation units (SYNC_RECIPIENT) of semaphores, stalls and events.
enum class Unit : uint8_t { Fe = 0x1, Ra = 0x5, Pe = 0x7, De = 0xB, Blt = 0x10 };

// Sub-opcodes of the multi-channel FE command (opcode 0x16).
enum class MultiChannelOp : uint16_t { SendSemaphore = 0x002, WaitSemaphore = 0x003, Event = 0x006 };

// The token of GL_SEMAPHORE_TOKEN, the STALL command and GL_STALL_TOKEN: FROM[4:0], TO[12:8].
constexpr uint32_t sync_token(Unit from, Unit to) { return uint32_t(from) | (uint32_t(to) << 8); }

}  // namespace cmd

// One rectangle of DRAW_2D (BOTTOM_RIGHT exclusive).
struct VivGcRect {
  uint16_t left, top, right, bottom;
};

class VivGcCommandWriter {
 public:
  VivGcCommandWriter() = default;
  explicit VivGcCommandWriter(ArrayView<uint32_t> words) : words_(words) {}

  bool ok() const { return ok_; }
  uint32_t position() const { return position_; }                 // words written
  uint32_t bytes() const { return position_ * 4; }
  ArrayView<uint32_t> written() const { return words_.first(position_); }
  uint32_t room() const { return static_cast<uint32_t>(words_.size()) - position_; }
  // Marks the writer failed (a caller-side check that the stream cannot continue).
  void fail() { ok_ = false; }

  // --- Commands
  void load_state(uint32_t state_offset, uint32_t value) { load_states(state_offset, ArrayView<const uint32_t>(&value, 1)); }
  // `values` to consecutive states from `state_offset` (byte offset, 4-aligned); FIXP converts 16.16 fixed point.
  void load_states(uint32_t state_offset, ArrayView<const uint32_t> values, bool fixp = false);
  // A LOAD_STATE of `count` states whose values the caller fills in at the returned view (zeroed): the uniform uploads and register lists.
  ArrayView<uint32_t> load_states_reserve(uint32_t state_offset, uint32_t count, bool fixp = false);
  void end() { simple(cmd::header(cmd::Opcode::End)); }
  void end_with_event(uint32_t event_id);
  void nop() { simple(cmd::kNopWord); }
  void wait(uint32_t delay_cycles);
  void link(uint32_t prefetch_words64, uint32_t address);
  void stall(cmd::Unit from, cmd::Unit to);
  // SEM + STALL: GL_SEMAPHORE_TOKEN(from, to), then the STALL command when the FE is stalled, or GL_STALL_TOKEN when another unit is.
  void semaphore_stall(cmd::Unit from, cmd::Unit to);
  void call(uint32_t prefetch_words64, uint32_t address, uint32_t return_prefetch, uint32_t return_address);
  void ret() { simple(cmd::header(cmd::Opcode::Return)); }
  void draw_2d(ArrayView<const VivGcRect> rectangles);
  void draw_primitives(cmd::Primitive type, uint32_t start, uint32_t primitive_count);
  void draw_indexed_primitives(cmd::Primitive type, uint32_t start, uint32_t primitive_count, uint32_t base_vertex);
  void draw_instanced(cmd::Primitive type, bool indexed, uint32_t vertex_count, uint32_t instance_count, uint32_t start_index);
  void chip_select(uint32_t core_mask);
  void wait_fence(uint32_t wait_cycles, uint32_t fence_address);
  void draw_indirect(cmd::Primitive type, bool indexed, uint32_t parameters_address);
  void compute_indirect(uint32_t parameters_address);
  void snap_pages(uint32_t units = cmd::kSnapPagesAll);
  // Multi-channel FE command plus its NOP word.
  void multi_channel(cmd::MultiChannelOp op, uint32_t argument);

  // Patches a word already written (the WAIT -> LINK splice is done by the ring with barriers; this is for building).
  void put(uint32_t index, uint32_t value);

 private:
  // Reserves `words` (made even, zeroed), or fails: an empty view.
  ArrayView<uint32_t> reserve(uint32_t words);
  void simple(uint32_t header_word);

  ArrayView<uint32_t> words_;
  uint32_t position_ = 0;
  bool ok_ = true;
};

// --- Validation of user streams (section 10 "Command validation (MMUv1 cores)").
enum class StreamError : uint8_t {
  None,
  Misaligned,            // the stream is not a whole number of 64-bit slots or the relocations are not ascending and 4-aligned
  ForbiddenCommand,      // LINK, CALL, END, WAIT, CHIP_SELECT, ... in a user stream
  Overrun,               // the last command runs past the end
  MissingRelocation,     // an address-carrying state written without a relocation at that word
  KernelState,           // FE20 (VG) streams: a write to a state the kernel owns (GL_EVENT, GL_FLUSH_MMU)
};
const char* stream_error_name(StreamError error);

struct StreamCheck {
  StreamError error = StreamError::None;
  uint32_t word = 0;     // the word index of the offending command or value
  uint32_t state = 0;    // the state byte offset, for MissingRelocation
};

// The address-carrying states (byte offset, consecutive count) of the 2D and 3D pipes.
struct AddressState {
  uint32_t offset;
  uint32_t count;
};
ArrayView<const AddressState> address_states();
bool is_address_state(uint32_t state_offset);
// The length in words of the command whose header is `header_word`, as the validator counts it; 0 for an opcode it does not accept.
uint32_t user_command_words(uint32_t header_word);

// `stream` is the user stream as copied; `relocation_offsets` the byte offsets of the address words relocations patch, ascending.
[[nodiscard]] StreamCheck check_user_stream(ArrayView<const uint32_t> stream, ArrayView<const uint32_t> relocation_offsets);

}  // namespace hardware::viv_gc
