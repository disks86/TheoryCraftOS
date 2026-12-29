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

// VDM and CDM control streams (Agx.md 10.3 to 10.6): a chunked writer for both data masters and a bounded reader that walks a stream
// through its links.
//
// Writer (Mesa's conventions of 10.3): chunks of 64 KiB aligned to 256 bytes come from IAgxStreamMemory; before each block, when fewer
// than 0x800 bytes are left in the chunk, a Stream link to a new chunk is written. Every block is far smaller than that reserve, so the
// link and the terminate (32 bytes for the VDM, 8 for the CDM) always fit. A VDM stream ends with the 32-byte Stream terminate (the word
// then seven zero words); a CDM stream with the 8-byte one. Failures are sticky: the first refused block leaves the writer failed and
// every later call returns the same status.
//
// Reader: follows Stream links (with return: pushes link + 8; a VDM barrier with Returns or a CDM Stream return pops), refuses unknown
// block types, the Index list "Unk 1/Unk 2 present" bits (their words have no known length, 10.4), a return with an empty stack, nesting
// deeper than kAgxMaxStreamDepth and streams longer than a block budget, and stops at Stream terminate.
#pragma once
#include <stdint.h>
#include "AgxChip.hpp"
#include "AgxStatus.hpp"
#include "AgxStructures.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::agx {

inline constexpr uint32_t kAgxStreamChunkBytes = 0x10000;
inline constexpr uint32_t kAgxStreamChunkAlignment = 0x100;
inline constexpr uint32_t kAgxStreamReserveBytes = 0x800;
inline constexpr uint32_t kAgxVdmTerminateBytes = 32;
inline constexpr uint32_t kAgxCdmTerminateBytes = 8;
inline constexpr uint32_t kAgxMaxStreamDepth = 16;     // the hardware's is unknown (Agx.md 19); Mesa's decoder allows nesting
inline constexpr uint64_t kAgxAddressLimit = 1ull << 40;

// Barrier words of Agx.md 10.3.
inline constexpr uint32_t kAgxVdmBarrierG13G = 0x20100960, kAgxVdmBarrierG13X = 0x25100970, kAgxVdmBarrierG14X = 0x21100960;
inline constexpr uint32_t kAgxVdmBarrierPassStart = 0x20000008;   // invalidate the USC cache
inline constexpr uint32_t kAgxVdmReturn = 0x28000000;
inline constexpr uint32_t kAgxCdmBarrier = 0x600fffff;
inline constexpr uint32_t kAgxCdmBarrierCommandStart = 0x60000168, kAgxCdmBarrierCommandStartG13X = 0x60000178;

// The VDM barrier after state later draws depend on, per chip class (G14G uses the G13G word).
constexpr uint32_t agx_vdm_barrier(ChipClass chip) {
  return chip == ChipClass::G13X ? kAgxVdmBarrierG13X : chip == ChipClass::G14X ? kAgxVdmBarrierG14X : kAgxVdmBarrierG13G;
}
// The CDM barrier the OpenGL driver puts at the start of a compute command (multi-cluster G13 adds bit 4).
constexpr uint32_t agx_cdm_command_start_barrier(ChipClass chip) {
  return chip == ChipClass::G13X ? kAgxCdmBarrierCommandStartG13X : kAgxCdmBarrierCommandStart;
}

enum class AgxDataMaster : uint8_t { Vdm, Cdm };

// GPU memory for stream chunks: `bytes` at `alignment`, CPU view and GPU address. Implemented by the device layer and by tests.
class IAgxStreamMemory {
 public:
  [[nodiscard]] virtual Status allocate(uint64_t bytes, uint64_t alignment, ByteView* cpu, uint64_t* gpu) = 0;

 protected:
  ~IAgxStreamMemory() = default;
};

// The resource counts word shared by VDM word 0, fragment word 0, CDM launch word 0 and rsrc_spec (11.2).
struct AgxResourceCounts {
  uint32_t uniform_halves = 0;            // 0..512
  uint32_t texture_states = 0;            // 0..256
  cs::SamplerStates sampler_states = cs::SamplerStates::k0;
  uint32_t preshader_registers = 0;       // 0..256 (general registers of the preamble)
};
// The Counts word; false when a count is out of range.
[[nodiscard]] bool agx_counts_word(const AgxResourceCounts& counts, uint32_t cf_bindings, uint32_t* out);

// A VDM state update (10.5): every present part in the fixed order.
struct AgxVdmStateUpdate {
  bool has_restart_index = false;
  uint32_t restart_index = 0;
  bool has_vertex_shader = false;               // words 0 and 1
  AgxResourceCounts counts;
  uint64_t pipeline = 0;                        // USC word block address (64-byte aligned, below 2^32)
  bool has_outputs = false;
  uint32_t output_count = 0;                    // 32-bit vertex outputs (both counts get it)
  bool has_tessellation = false;
  cs::VDMStateTessellation tessellation;
  bool has_vertex_unknown = false;
  cs::VDMStateVertexUnknown vertex_unknown;
  bool has_tessellation_scale = false;
  uint32_t tessellation_scale = 0;              // fp16 bits
};

// An Index list block (10.4).
struct AgxDraw {
  cs::Primitive primitive = cs::Primitive::kTriangles;
  bool indexed = false;
  cs::IndexSize index_size = cs::IndexSize::kU16;
  uint64_t index_buffer = 0;                    // address of the first index used
  uint32_t index_buffer_bytes = 0;              // bytes from index_buffer on (aligned up to 4 when stored)
  bool restart = false;
  bool indirect = false;
  uint64_t indirect_buffer = 0;                 // indirect: the draw record
  uint32_t count = 0;                           // direct: vertices or indices
  uint32_t instances = 1;                       // direct: nonzero
  uint32_t start = 0;                           // direct: first vertex, or the index bias
};

// A CDM launch (10.6).
struct AgxCdmLaunch {
  AgxResourceCounts counts;
  cs::CDMMode mode = cs::CDMMode::kDirect;
  uint64_t pipeline = 0;                        // USC word block address (64-byte aligned, below 2^32)
  bool g14x = false;                            // the extra word of generation 14 with several clusters
  uint32_t global[3] = {1, 1, 1};               // direct: thread counts
  uint32_t local[3] = {1, 1, 1};                // direct and indirect global: workgroup size
  uint64_t indirect = 0;                        // indirect modes: buffer address (4-byte aligned)
};

class AgxStreamWriter {
 public:
  AgxStreamWriter(IAgxStreamMemory& memory, AgxDataMaster master) : memory_(memory), master_(master) {}

  // Allocates the first chunk.
  [[nodiscard]] Status begin();
  uint64_t start_address() const { return start_; }
  // Where the next block goes.
  uint64_t cursor_address() const { return chunk_gpu_ + used_; }
  Status status() const { return status_; }
  bool linked() const { return linked_; }

  // VDM blocks.
  [[nodiscard]] Status ppp_state(uint64_t record, uint32_t words);
  [[nodiscard]] Status vdm_barrier(uint32_t word);
  [[nodiscard]] Status vdm_state(const AgxVdmStateUpdate& update);
  [[nodiscard]] Status draw(const AgxDraw& draw);
  [[nodiscard]] Status vdm_return() { return vdm_barrier(kAgxVdmReturn); }

  // CDM blocks.
  [[nodiscard]] Status launch(const AgxCdmLaunch& launch);
  [[nodiscard]] Status cdm_barrier(uint32_t word);
  [[nodiscard]] Status cdm_return();

  // Both: a jump or call to `target` (4-byte aligned, below 2^40).
  [[nodiscard]] Status link(uint64_t target, bool with_return);
  // Ends the stream. For the CDM `end_address` receives the value for cdm_ctrl_stream_end with the Vulkan driver's convention (the
  // address after the terminate, or start + 64 KiB when the stream went through a link); may be null.
  [[nodiscard]] Status terminate(uint64_t* end_address);

 private:
  [[nodiscard]] Status room(uint32_t bytes);
  [[nodiscard]] Status emit(ConstByteView bytes);
  [[nodiscard]] Status new_chunk(bool link_from_current);
  Status fail(Status status) {
    if (status_ == Status::Ok) status_ = status;
    return status_;
  }

  IAgxStreamMemory& memory_;
  AgxDataMaster master_;
  ByteView chunk_;
  uint64_t chunk_gpu_ = 0;
  uint64_t start_ = 0;
  uint32_t used_ = 0;
  bool begun_ = false;
  bool linked_ = false;
  bool terminated_ = false;
  Status status_ = Status::Ok;
};

// ---------------------------------------------------------------------------------------------------------------- reading a stream

// Reads GPU memory for the walker: false if the range is not readable.
class IAgxStreamReader {
 public:
  [[nodiscard]] virtual bool read(uint64_t gpu, ByteView out) const = 0;

 protected:
  ~IAgxStreamReader() = default;
};

enum class AgxBlockKind : uint8_t {
  PppState, VdmBarrier, VdmState, IndexList, Tessellate, Link, Terminate,   // VDM
  Launch, CdmBarrier, CdmReturn,                                            // CDM (Link and Terminate shared)
};

struct AgxStreamBlock {
  AgxBlockKind kind;
  uint64_t address;
  uint32_t bytes;
  uint32_t word0;
  // Decoded parts (valid for their kind).
  uint64_t target = 0;               // Link: target; PppState: record address
  bool with_return = false;          // Link
  uint32_t ppp_words = 0;            // PppState
  AgxVdmStateUpdate state;           // VdmState
  AgxDraw draw;                      // IndexList
  AgxCdmLaunch launch;               // Launch
};

struct AgxWalkLimits {
  uint32_t max_blocks = 1u << 16;
  bool g14x = false;                 // CDM launches carry the G14X word
};

// Walks the stream at `start`; calls visit(const AgxStreamBlock&) -> bool (false stops with Invalid). Returns Ok at Stream terminate.
[[nodiscard]] Status agx_walk_stream_impl(const IAgxStreamReader& memory, AgxDataMaster master, uint64_t start, const AgxWalkLimits& limits,
                                          bool (*visit)(void* context, const AgxStreamBlock& block), void* context);

template <class Visit>
[[nodiscard]] Status agx_walk_stream(const IAgxStreamReader& memory, AgxDataMaster master, uint64_t start, const AgxWalkLimits& limits,
                                     Visit&& visit) {
  auto* target = &visit;
  using Target = decltype(target);
  return agx_walk_stream_impl(
      memory, master, start, limits, [](void* context, const AgxStreamBlock& block) { return (*static_cast<Target>(context))(block); },
      target);
}

}  // namespace hardware::agx
