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

// Compiled networks for the Cloud AI 100 (docs/Hardware/Qualcomm/CloudAi100.md 9.5, 11.6; CloudAi100.Metadata.md 1, 4 and 5): the QPC program
// container and its named segments, the sections of the network ELF, the raw `AICMetadata` record with everything it points to, the same
// information in its FlatBuffers encoding (`metadata_fb`), and the DBC slices of one inference built from the metadata's DMA list with the card
// addresses of 9.5.
//
// Every input here is untrusted (a file from disk): every offset and count is checked against the bytes it lies in before use, with arithmetic
// that cannot wrap, and nothing is read outside the given view. The parsed records keep views into the input, which must outlive them.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicDbcFormat.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::qcom_aic {

enum class NetworkStatus : uint8_t {
  Ok,
  Truncated,     // an offset or a count reaches past the end of its bytes
  BadMagic,      // not a QPC container, not an ELF
  BadVersion,    // a container or metadata version this unit does not read
  BadLayout,     // a field outside its rules (misaligned record, name without NUL, unknown address space, ...)
  NotFound,      // no segment or section of that name
  Unsupported,   // what the data path cannot express (more than four semaphore operations, more than one doorbell, ...)
  NoMemory,
};
const char* network_status_name(NetworkStatus status);

// --- Metadata 5: the QPC container
inline constexpr uint32_t kQpcMagic = 0x00A1CD7C;
inline constexpr uint8_t kQpcMajor = 0, kQpcMinor = 1;
inline constexpr uint64_t kQpcHeaderBytes = 40, kQpcSegmentBytes = 32;
enum class QpcCompression : uint16_t { FastPath = 0, SlowPath = 1 };

struct QpcSegment {
  StringView name;
  ConstByteView data;
  uint64_t offset = 0;   // constants.bin: the size of the statically mapped constants; 0 otherwise
};
struct QpcContainer {
  explicit QpcContainer(allocators::IAllocator& allocator) : segments(allocator) {}
  uint8_t major = 0, minor = 0;
  QpcCompression compression = QpcCompression::SlowPath;
  List<QpcSegment> segments;
  const QpcSegment* find(StringView name) const;
};
// A file as written to disk (SLOWPATH, `base` 0): the header, the segment records and the names and data they point to. The container's `size`
// must not exceed the file.
[[nodiscard]] NetworkStatus parse_qpc(ConstByteView file, QpcContainer& out);
// A segment's 32-bit CRC record (`network.elf.crc`, `metadata.crc`, ...).
[[nodiscard]] NetworkStatus qpc_crc(const QpcContainer& qpc, StringView name, uint32_t* crc);

// --- 11.6: the network ELF. ELF32 or ELF64, little-endian (Hexagon images are ELF32); the section of that name (`metadata`, `metadata_fb`,
// `image_crc32`). A section without file contents (SHT_NOBITS) is NotFound.
[[nodiscard]] NetworkStatus elf_section(ConstByteView elf, StringView name, ConstByteView* out);

// --- Metadata 1: the raw metadata
inline constexpr uint16_t kMetadataMajor = 1;
inline constexpr uint64_t kMetadataBytes = 160, kDmaRequestBytes = 48, kSemaphoreOpBytes = 8, kDoorbellOpBytes = 16,
                          kNspMulticastTableBytes = 16, kNspMulticastEntryBytes = 24, kHostMulticastTableBytes = 16,
                          kHostMulticastEntryBytes = 8, kThreadDescriptorBytes = 16, kConstantMappingBytes = 16;
inline constexpr uint16_t kFirstPortId = 100, kHostInputPort = 100, kHostOutputPort = 101;
inline constexpr uint64_t kMcidWindowBytes = 0x800000;   // 9.5: each MCID's window of the MCID space

enum class MdSemaphoreOp : uint8_t { Nop = 0, Init = 1, Inc = 2, Dec = 3, WaitEq = 4, WaitGe = 5, P = 6 };
enum class MdSync : uint8_t { Post = 0, Pre = 1 };
enum class MdDoorbellSize : uint8_t { Bits8 = 0, Bits16 = 1, Bits32 = 2 };
enum class MdAddressSpace : uint8_t { Multicast = 0, Ddr = 1 };
enum class MdDirection : uint8_t { In = 0, Out = 1 };
enum class MdMulticastSpace : uint8_t { L2tcm = 0, Vtcm = 1 };
inline constexpr uint8_t kMdThreadHmx = 1, kMdThreadHvx = 2;

struct MdSemaphore {
  uint16_t number = 0, value = 0;
  MdSemaphoreOp op = MdSemaphoreOp::Nop;
  MdSync sync = MdSync::Post;
  uint8_t in_fence = 0, out_fence = 0;
};
struct MdDoorbell {
  uint64_t offset = 0;
  uint32_t data = 0;
  uint16_t mc_id = 0;
  MdDoorbellSize size = MdDoorbellSize::Bits32;
};
struct MdDmaRequest {
  uint64_t host_offset = 0, dev_offset = 0;
  uint32_t size = 0;
  uint16_t num = 0;     // the host buffer
  uint16_t mc_id = 0;
  MdAddressSpace space = MdAddressSpace::Ddr;
  MdDirection direction = MdDirection::In;
  uint16_t port_id = 0;
  uint8_t semaphore_count = 0, doorbell_count = 0;
  MdSemaphore semaphores[4];   // the first four (more: Unsupported when slices are built)
  MdDoorbell doorbell;         // the first one, if any
};
struct MdMulticastEntry {   // AICMDNSPMulticastEntry
  uint64_t base_offset = 0;
  uint32_t mask = 0, size = 0;
  MdMulticastSpace space = MdMulticastSpace::L2tcm;
  uint8_t dynamic = 0;
};
struct MdHostMulticastEntry {
  uint32_t mask = 0, size = 0;
};
struct MdThread {
  uint64_t entry_point = 0;
  uint8_t type_mask = 0;
};
struct MdConstantMapping {
  uint64_t data_base_offset = 0;
  uint32_t core_mask = 0, size = 0;
};

struct NetworkMetadata {
  explicit NetworkMetadata(allocators::IAllocator& allocator)
      : dma_requests(allocator), nsp_multicast(allocator), nsp_multicast_counts(allocator), host_multicast(allocator), threads(allocator),
        constant_mappings(allocator) {}
  uint16_t major = 0, minor = 0;
  StringView network_name;
  // The initial contents of the L2TCM: l2tcm_init_size bytes (L2TCMInitSize), of which `l2tcm_init` gives the first ones. The raw record always
  // gives all of them; a FlatBuffers vector may be shorter, and the bytes after it are zero (the runtime fills the buffer of L2TCMInitSize bytes
  // from index 0 with the vector).
  ConstByteView l2tcm_init;
  uint32_t l2tcm_init_size = 0;
  // The initial values of the semaphores, little-endian 32-bit words (FlatBuffers `semaphoreInitState` is [uint32]). Raw: numSemaphores words at
  // semaphoreInitStateOffset, none when that offset is 0. FlatBuffers: the vector, none when it is absent.
  ConstByteView semaphore_init;
  uint64_t raw_struct_version_length = 0;   // FlatBuffers only (no raw counterpart)
  uint32_t required_fields = 0;             // FlatBuffers `requiredFields` entries (each one a field this reader knows)
  uint64_t static_shared_ddr = 0, dynamic_shared_ddr = 0, static_constants = 0, dynamic_constants = 0, exit_doorbell_offset = 0,
           network_heap = 0;
  uint32_t l2_cached_ddr = 0, vtcm = 0, l2tcm = 0;
  uint16_t exec_context_major = 0, nsps = 0, semaphores = 0;
  uint8_t hw_major = 0, hw_minor = 0;
  bool static_shared_ddr_ecc = false, dynamic_shared_ddr_ecc = false, static_constants_ecc = false, dynamic_constants_ecc = false,
       single_vtcm_page = false, hvx_fp = false, hmx_fp = false;
  List<MdDmaRequest> dma_requests;
  List<MdMulticastEntry> nsp_multicast;        // every NSP's table, one after the other
  List<uint16_t> nsp_multicast_counts;         // entries of NSP 0, 1, ... (numNSPs tables)
  List<MdHostMulticastEntry> host_multicast;
  List<MdThread> threads;
  List<MdConstantMapping> constant_mappings;
};
// The `metadata` section of a network ELF.
[[nodiscard]] NetworkStatus parse_metadata(ConstByteView section, NetworkMetadata& out);

// --- Metadata 4: the `metadata_fb` section, a FlatBuffers buffer with root table `Metadata`, read into the same record as the raw section.
// The buffer is verified as it is read, with the FlatBuffers verifier's rules: every offset nonzero, below 2^31 and inside the buffer; tables
// 4-aligned, vtables 2-aligned with an even size of at least 4 and inside the buffer; a field inside its table's inline size and aligned to its
// width; vectors 4-aligned with their elements inside the buffer; strings NUL-terminated inside it. Missing scalars read as 0, missing vectors
// as empty. The same value rules as the raw reader apply (version 1, enumerations in range, L2TCMInitState not longer than L2TCMInitSize and
// L2TCMInitSize not above L2TCMSize, thread types), and a count the raw record could not hold (more than 255 semaphore or doorbell
// operations in a request, more than 65535 requests, entries, threads or mappings) is Unsupported. Every `requiredFields` entry must name a
// field this reader knows (mdfb::kKnownFields), as the runtime's compatibility check demands: an unknown one is Unsupported. A buffer that
// makes the reader visit more tables than a quarter of its bytes (tables shared between parents, which no writer produces) is BadLayout, so
// the work stays linear in the size of the input.
[[nodiscard]] NetworkStatus parse_metadata_fb(ConstByteView section, NetworkMetadata& out);
// The metadata of a network ELF the way the runtime picks it (Metadata 4): `metadata_fb` when the ELF has that section, the raw `metadata`
// otherwise. A `metadata_fb` that is present but fails is the result (no fall back to the raw section).
[[nodiscard]] NetworkStatus parse_network_metadata(ConstByteView elf, NetworkMetadata& out);

// --- 9.5, 11.6: the DBC slices of one host buffer
struct NetworkBases {   // from the NNC activate response (`nnc_cmd_activate_response_t`)
  uint64_t mcid_base = 0;
  uint64_t static_ddr_base = 0;
};
// Every DMA request of `metadata` for host buffer `buffer` in `direction` (In: dbc::Direction::ToDevice, Out: FromDevice), in metadata order,
// as slices for QcomAicDataPath::attach_slices: offset `hostOffset`, size `size`, card address per 9.5, the doorbell (address per 9.5, data,
// width) and up to four semaphores with their opcode, sync, fences, number and value. Unsupported when a request has more than four semaphore
// operations or more than one doorbell; BadLayout for a semaphore number above 31, a value above 0xfff or an address that wraps.
[[nodiscard]] NetworkStatus metadata_slices(const NetworkMetadata& metadata, const NetworkBases& bases, uint16_t buffer, MdDirection direction,
                                            List<dbc::Slice>& out);
// The card address of a DMA request and of a doorbell (9.5). False when the sum wraps.
[[nodiscard]] bool dma_card_address(const MdDmaRequest& request, const NetworkBases& bases, uint64_t* address);
[[nodiscard]] bool doorbell_card_address(const MdDoorbell& doorbell, const NetworkBases& bases, uint64_t* address);

}  // namespace hardware::qcom_aic
