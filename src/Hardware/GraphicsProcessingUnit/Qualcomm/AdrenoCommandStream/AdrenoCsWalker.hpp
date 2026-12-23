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

// Walks a command stream the way the CP fetches it (docs/Hardware/Qualcomm/AdrenoCommandStream.md 10.2, 10.4, 11.1, 18 item 1): the ring between
// RPTR and WPTR, the IB1s it calls, the IB2s they call, and the draw-state group IBs registered with CP_SET_DRAW_STATE. Every packet is handed to a
// visitor (a crash dump prints them; a checker looks at them). The input is untrusted: what the GPU wrote, or what user space submitted. The walker
// checks what the document makes a rule and stops at the first break:
//
//   - every header is well formed for the generation (AdrenoCsPm4.hpp decode_header);
//   - every packet ends inside its buffer (all drivers build IBs that end on a packet boundary; the CP's behaviour otherwise is undocumented);
//   - an IB call has its full payload, a dword-aligned address, a size of 1 to 2^20 - 1 dwords, and memory behind it that can be read;
//   - there are two IB levels: the ring calls IB1s, an IB1 calls IB2s, an IB2 calls nothing;
//   - CP_INDIRECT_BUFFER_CHAIN (A5xx+) is the last packet of an IB1 or IB2, and never in the ring or a draw-state group;
//   - a draw-state group IB calls no IB and does not chain;
//   - at most `max_buffers` buffers are entered (a chain can loop).
//
// GPU memory is read through IGpuMemory, which the caller backs with its address space (the SMMU tables, a dump, a test map).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::adreno_cs {

// Reads GPU virtual memory. False when [address, address + out.size()) is not (all) readable.
class IGpuMemory {
 public:
  [[nodiscard]] virtual bool read(uint64_t gpu_address, ByteView out) = 0;

 protected:
  ~IGpuMemory() = default;
};

enum class StreamLevel : uint8_t { Ring, Ib1, Ib2, DrawState };
const char* stream_level_name(StreamLevel level);

struct StreamPacket {
  StreamLevel level = StreamLevel::Ring;
  uint64_t address = 0;                 // GPU address of the header
  PacketHeader header;
  ArrayView<const uint32_t> payload;    // valid during the visit only
};

class IStreamVisitor {
 public:
  // Return false to stop the walk (not an error).
  virtual bool packet(const StreamPacket& packet) = 0;

 protected:
  ~IStreamVisitor() = default;
};

enum class WalkError : uint8_t {
  None,
  BadHeader,         // a header that is not well formed (report.header has the reason)
  PacketPastEnd,     // a packet runs past the end of its buffer
  ShortPayload,      // an IB call or CP_SET_DRAW_STATE whose payload is too short for its layout
  IbTooDeep,         // an IB2 (or a draw-state group) calls an IB
  IbMisaligned,      // an IB address that is not dword aligned
  IbBadSize,         // an IB of 0 dwords or over 2^20 - 1
  IbUnreadable,      // IGpuMemory could not read the IB
  ChainNotLast,      // CP_INDIRECT_BUFFER_CHAIN is not the last packet of its buffer
  ChainNotAllowed,   // CP_INDIRECT_BUFFER_CHAIN in the ring or in a draw-state group
  TooManyBuffers,    // more than max_buffers entered
  OutOfMemory,
  BadRing,           // RPTR or WPTR outside the ring
};
const char* walk_error_name(WalkError error);

struct WalkOptions {
  bool follow_ibs = true;           // enter IB1 and IB2 calls (false: visit the calls only)
  bool follow_draw_state = true;    // enter draw-state group IBs
  uint32_t max_buffers = 4096;
};

struct WalkReport {
  WalkError error = WalkError::None;
  HeaderError header = HeaderError::None;   // for BadHeader
  StreamLevel level = StreamLevel::Ring;     // where the error is
  uint64_t address = 0;                      // GPU address of the packet with the error (or of the IB for IbUnreadable)
  uint32_t packets = 0;                      // packets visited
  uint32_t buffers = 0;                      // IBs entered (not counting the ring or the first buffer)
  bool stopped = false;                      // the visitor stopped the walk
};

class StreamWalker {
 public:
  // `memory` may be null when no IB is to be followed; an IB call is then only visited.
  StreamWalker(allocators::IAllocator& allocator, Generation generation, IGpuMemory* memory, IStreamVisitor& visitor, WalkOptions options = {})
      : allocator_(allocator), generation_(generation), memory_(memory), visitor_(visitor), options_(options) {}

  // Walks `dwords`, a buffer at GPU address `address` of level `level` (the ring, or an IB taken on its own). True when the walk found no break of
  // the rules (also when the visitor stopped it); the report says what was found either way.
  [[nodiscard]] bool walk(ArrayView<const uint32_t> dwords, uint64_t address, StreamLevel level, WalkReport* report);
  // Walks what the CP has still to execute in a ring of ring.size() dwords at `ring_address`: from `rptr` up to `wptr`, wrapping at the end.
  [[nodiscard]] bool walk_ring(ArrayView<const uint32_t> ring, uint64_t ring_address, uint32_t rptr, uint32_t wptr, WalkReport* report);

 private:
  struct Buffer {
    ArrayView<const uint32_t> dwords;
    uint64_t address = 0;           // of dword 0
    uint32_t wrap_dwords = 0;       // ring: addresses wrap after this many dwords from ring_base
    uint64_t ring_base = 0;
    uint32_t ring_start = 0;        // ring: index of dword 0 within the ring
    uint64_t address_of(uint64_t index) const {
      if (wrap_dwords == 0) return address + index * 4;
      return ring_base + ((ring_start + index) % wrap_dwords) * 4;
    }
  };
  [[nodiscard]] bool walk_buffer(Buffer buffer, StreamLevel level, WalkReport* report, uint32_t depth);
  bool fail(WalkReport* report, WalkError error, StreamLevel level, uint64_t address) {
    report->error = error;
    report->level = level;
    report->address = address;
    return false;
  }
  // Loads an IB into `storage` (checked address, size and readability).
  [[nodiscard]] bool load(uint64_t address, uint32_t dwords, List<uint32_t>& storage, StreamLevel level, uint64_t packet_address, WalkReport* report);
  [[nodiscard]] bool call(uint64_t address, uint32_t dwords, StreamLevel level, uint64_t packet_address, WalkReport* report, uint32_t depth);

  allocators::IAllocator& allocator_;
  Generation generation_;
  IGpuMemory* memory_;
  IStreamVisitor& visitor_;
  WalkOptions options_;
  bool stop_ = false;
};

// One packet as a dump line: "IB1 0x100001000: CP_EVENT_WRITE (0x46) count 4".
void format_stream_packet(Generation generation, const StreamPacket& packet, FixedString<192>& out);

}  // namespace hardware::adreno_cs
