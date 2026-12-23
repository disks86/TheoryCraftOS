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

// The Radeon submission request (docs/Hardware/AMD/RadeonKmsCore.md 10.5 and 17, Uapi companion): the CS ioctl structure and its
// chunks copied in from user memory, the FLAGS chunk and the ring it selects, the acceptance rule for VM and non-VM submissions,
// the relocation priorities and placement domains and the order buffers are validated in, the CP packet header and the NOP
// relocation reference every family checker uses.
//
// Everything here is a pure function of what user space passed and of facts the family unit supplies (which rings have a checker,
// whether the VM manager runs). Every length and index that comes from user space is checked before it is used; nothing is read
// outside the copied chunks.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

// The outcome of a request, as the ioctl answers it (the errno it maps to in brackets).
enum class CsError : uint8_t {
  Ok,
  Fault,        // user memory could not be read (-EFAULT)
  NoMemory,     // a copy could not be allocated (-ENOMEM)
  Invalid,      // the request breaks a rule (-EINVAL)
  NotFound,     // a relocation names no buffer (-ENOENT; the caller's lookup)
};
const char* cs_error_name(CsError error);
// The negative errno of an error (0 for Ok), as the DRM ioctl returns it.
int32_t cs_errno(CsError error);

// User memory of the calling process. False if any byte of the range cannot be read or written (the ioctl then fails with -EFAULT).
class IAmdRadeonUserMemory {
 public:
  [[nodiscard]] virtual bool copy_from_user(uint64_t address, ByteView out) = 0;
  [[nodiscard]] virtual bool copy_to_user(uint64_t address, ConstByteView in) = 0;

 protected:
  IAmdRadeonUserMemory() = default;
  ~IAmdRadeonUserMemory() = default;
};

namespace cs {
inline constexpr uint32_t kChunkRelocs = 1;
inline constexpr uint32_t kChunkIb = 2;
inline constexpr uint32_t kChunkFlags = 3;
inline constexpr uint32_t kChunkConstIb = 4;
inline constexpr uint32_t kFlagKeepTiling = 1;
inline constexpr uint32_t kFlagUseVm = 2;
inline constexpr uint32_t kFlagEndOfFrame = 4;
inline constexpr uint32_t kRingGfx = 0, kRingCompute = 1, kRingDma = 2, kRingUvd = 3, kRingVce = 4;
inline constexpr uint32_t kRelocWords = 4;                 // handle, read domains, write domain, flags
inline constexpr uint32_t kRelocPriorityMask = 0xf;
inline constexpr uint32_t kForcedPriority = 32;            // reserved for placements the kernel forces
inline constexpr uint32_t kPriorityLevels = kForcedPriority + 1;
inline constexpr uint32_t kIbVmMaxWords = 65536;           // 10.2
// Limits this parser adds (the reference has none beyond its allocator): a chunk list longer than this and a chunk larger than this
// are refused with Invalid. Mesa sends at most four chunks; an IB larger than the IB pool could never be scheduled.
inline constexpr uint32_t kMaxChunks = 64;
inline constexpr uint32_t kMaxChunkWords = (1u << 20) / 4;   // the 1 MiB IB pool (9.4)
}  // namespace cs

// What the family unit says about its rings (10.5 rule 1).
struct CsRingSupport {
  bool vm_enabled = false;              // the VM manager runs (Cayman and later with VM support)
  bool checker[kRingCount] = {};        // the family has a command checker for the ring (non-VM submissions)
  bool vm_checker[kRingCount] = {};     // the family has the lighter VM checker for the ring (VM submissions)
};

// 10.5, ring selection from the FLAGS chunk. False: the ring value is unknown, or DMA on a chip before RV770.
[[nodiscard]] bool cs_select_ring(const AmdRadeonChip& chip, uint32_t ring_value, int32_t priority, RingIndex* ring);

// The submission after parsing: the chunks copied into kernel memory, the flags and the ring.
class AmdRadeonCsRequest {
 public:
  explicit AmdRadeonCsRequest(allocators::IAllocator& allocator) : ib_(allocator), const_ib_(allocator), relocs_(allocator) {}

  // Parses the 32-byte drm_radeon_cs structure in `cs` and reads the chunk pointer array, each chunk header and each chunk's data
  // through `memory`. A request with no chunks is valid and does nothing (has_ib() is false), as in the reference interface.
  [[nodiscard]] CsError parse(const AmdRadeonChip& chip, const CsRingSupport& support, ConstByteView cs, IAmdRadeonUserMemory& memory);

  uint32_t cs_id() const { return cs_id_; }
  uint32_t flags() const { return flags_; }
  bool use_vm() const { return (flags_ & cs::kFlagUseVm) != 0; }
  uint32_t ring_value() const { return ring_value_; }
  int32_t priority() const { return priority_; }
  RingIndex ring() const { return ring_; }
  bool has_ib() const { return has_ib_; }
  bool has_relocs() const { return has_relocs_; }
  // The constant-engine IB is used only on Tahiti and later in a VM submission; elsewhere it is read and ignored, as the reference does.
  bool has_const_ib() const { return has_const_ib_; }
  ArrayView<const uint32_t> ib() const { return ib_.view(); }
  // The IB for a checker that patches relocations in place (the UVD and VCE checkers, 13.1, 13.2).
  ArrayView<uint32_t> writable_ib() { return ib_.view(); }
  ArrayView<const uint32_t> const_ib() const { return const_ib_.view(); }
  ArrayView<const uint32_t> relocs() const { return relocs_.view(); }
  // Whole 4-word entries in the RELOCS chunk (a trailing partial entry is ignored).
  uint32_t reloc_count() const { return static_cast<uint32_t>(relocs_.count() / cs::kRelocWords); }

 private:
  [[nodiscard]] CsError copy_chunk(IAmdRadeonUserMemory& memory, uint64_t address, uint32_t words, List<uint32_t>& out);

  List<uint32_t> ib_, const_ib_, relocs_;
  uint32_t cs_id_ = 0, flags_ = 0, ring_value_ = cs::kRingGfx;
  int32_t priority_ = 0;
  RingIndex ring_ = RingIndex::Gfx;
  bool has_ib_ = false, has_relocs_ = false, has_const_ib_ = false;
};

// 10.5 rule 2: one relocation entry as user space wrote it.
struct CsReloc {
  uint32_t handle = 0;
  uint32_t read_domains = 0;
  uint32_t write_domain = 0;
  uint32_t flags = 0;
};
// Entry `index` of a RELOCS chunk; false past the last whole entry.
[[nodiscard]] bool cs_reloc_at(ArrayView<const uint32_t> relocs, uint32_t index, CsReloc* out);

// What the buffer behind a relocation is (the caller's lookup by handle).
struct CsBufferFacts {
  bool user_pointer = false;    // created by GEM_USERPTR
  bool dma_buf_shared = false;  // exported through dma-buf
};

// Where a relocated buffer may go and in which order it is validated.
struct CsPlacement {
  uint32_t priority = 0;     // 0 to 31 from user space, 32 forced
  uint32_t preferred = 0;    // domains (gem domain bits: GTT 2, VRAM 4)
  uint32_t allowed = 0;
  bool shared = false;       // only read (no write domain): the buffer's fence is attached as shared
};

// 10.5 rule 2 for relocation number `index` of a submission on `ring`. `agp_board`: the function has an AGP capability (UVD forces
// every relocation into VRAM on such boards and on RS780/RS880). Invalid: the CPU domain was asked for, a user-pointer buffer without
// GTT, or a dma-buf buffer with nothing but VRAM allowed.
[[nodiscard]] CsError cs_place_relocation(const AmdRadeonChip& chip, RingIndex ring, bool agp_board, uint32_t index, const CsReloc& reloc,
                                          const CsBufferFacts& buffer, CsPlacement* out);
// 10.5 rule 3: the validation order, highest priority first, in submission order within one priority. `order` gets the indices of
// `placements`. False if the list could not be allocated.
[[nodiscard]] bool cs_validation_order(ArrayView<const CsPlacement> placements, List<uint32_t>& order);

// 10.5 packet header.
enum class CsPacketType : uint8_t { Register = 0, Filler = 2, Command = 3 };
struct CsPacket {
  uint32_t index = 0;          // word of the header
  uint32_t words = 0;          // header plus payload (count + 2; 1 for a filler)
  CsPacketType type = CsPacketType::Filler;
  uint32_t count = 0;          // the header's count field (payload words - 1); 0 for a filler
  uint32_t reg = 0;            // type 0: byte offset of the first register
  bool one_register = false;   // type 0, before R600: every value goes to the same register
  uint32_t opcode = 0;         // type 3
};
namespace cs {
inline constexpr uint32_t kPacket3Nop = 0x10;
}
// Parses the packet at `index` of `ib`. `r600_layout`: register field bits 15:0 (R600 and later) instead of 12:0 with the one-register
// bit 15. Invalid: the index is past the end, the type is 1, or the packet runs past the end of the IB.
[[nodiscard]] CsError cs_parse_packet(ArrayView<const uint32_t> ib, uint32_t index, bool r600_layout, CsPacket* out);
// Whether the packet at `index` is a type-3 NOP (a relocation reference).
bool cs_next_is_nop(ArrayView<const uint32_t> ib, uint32_t index, bool r600_layout);

// The relocation a packet refers to: the NOP that follows it carries the word offset of the entry in the RELOCS chunk.
struct CsRelocRef {
  uint32_t entry = 0;          // relocation number (word offset / 4)
  uint64_t legacy_offset = 0;  // the "no memory manager" form: entry word 0 low, word 3 high
};
// Reads the NOP at `*index` (and moves `*index` past it). `legacy` takes the offset from the entry itself. Invalid: no RELOCS chunk,
// the next packet is not a type-3 NOP or has no payload, or the offset does not name a whole entry inside the chunk.
[[nodiscard]] CsError cs_next_relocation(ArrayView<const uint32_t> ib, uint32_t* index, bool r600_layout, ArrayView<const uint32_t> relocs,
                                         bool legacy, CsRelocRef* out);

// Walks an IB packet by packet (what every family checker loops over).
class AmdRadeonCsCursor {
 public:
  AmdRadeonCsCursor(ArrayView<const uint32_t> ib, bool r600_layout) : ib_(ib), r600_(r600_layout) {}
  bool at_end() const { return index_ >= ib_.size(); }
  uint32_t index() const { return index_; }
  // The next packet, and moves past it. Invalid as cs_parse_packet; at the end, Invalid too (check at_end() first).
  [[nodiscard]] CsError next(CsPacket* packet);
  // The relocation reference that follows the packet just read.
  [[nodiscard]] CsError relocation(ArrayView<const uint32_t> relocs, bool legacy, CsRelocRef* out) {
    return cs_next_relocation(ib_, &index_, r600_, relocs, legacy, out);
  }
  // A payload word of a packet (false outside it).
  [[nodiscard]] bool payload(const CsPacket& packet, uint32_t word, uint32_t* value) const;

 private:
  ArrayView<const uint32_t> ib_;
  uint32_t index_ = 0;
  bool r600_ = false;
};

}  // namespace hardware::amd_radeon
