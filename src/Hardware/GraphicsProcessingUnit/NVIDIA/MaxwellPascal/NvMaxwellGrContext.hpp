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

// The graphics context of a Maxwell / Pascal channel (docs/Hardware/Nvidia/MaxwellPascal.md section 11.2, with 7.10 golden-context steps 2
// and 6): the sizes of the three global context buffers (page pool, bundle circular buffer, attribute circular buffer), the patch-list
// writes that point PGRAPH at them and the attribute setup of each scheme (Maxwell, GP100, GP102+), the MMIO patch list itself (a 4 KiB
// buffer of {address, value} pairs), the context image of a new channel (a copy of the golden image with the header words patched for
// NVIDIA's or nouveau's firmware), and the context pointer of the instance block (+0x210 / +0x214).
//
//   NvMaxwellGrBufferSizes sizes;  s = nvmaxwell_gr_buffer_sizes(chip, topo, &sizes);   // allocate and map the three buffers
//   s = nvmaxwell_gr_buffer_writes(chip, topo, {pp_va, bundle_va, attrib_va}, sizes, &writes);
//   NvMaxwellPatchList patch(patch_buffer);  s = patch.add(writes);
//   s = nvmaxwell_gr_context_from_golden(golden, context, {patch_va, patch.count(), nouveau_fw});
//   s = nvmaxwell_gr_bind_context(instance, context_va);
//
// Everything here is computation over memory the caller owns; no register is touched. Not synchronized: the channel's owner calls it
// under the device lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint32_t kGrPagePoolAlign = 0x100, kGrBundleAlign = 0x100, kGrAttribAlign = 0x1000;
inline constexpr uint64_t kGrBufferVaLimit = 1ull << 40;   // the fields hold address >> 8 / >> 12 in 32 / 28 bits (40-bit addresses)

struct NvMaxwellGrBufferSizes {
  uint32_t page_pool = 0;   // 0x8000 (GM107, GM20B), 0x20000 (GM200, Pascal)
  uint32_t bundle = 0;      // 0x3000 (GM20B 0x1800)
  uint32_t attrib = 0;      // from the topology (11.2 "Attribute buffer size")
};

// The sizes of 11.2. BadTopology for a topology without GPCs or TPCs, or with counts past the unit's limits.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_buffer_sizes(const NvMaxwellChip& chip, const NvMaxwellGrTopology& topo, NvMaxwellGrBufferSizes* out);

// The buffers' GPU virtual addresses in the channel's address space.
struct NvMaxwellGrBufferAddresses {
  uint64_t page_pool = 0, bundle = 0, attrib = 0;
};

// 11.2 patch writes 1-4 in order (page pool, bundle buffer, attribute buffer, attribute setup), as plain register writes (mask all-ones) for
// the patch list. BadArgument for an address that is not aligned (0x100, 0x100, 0x1000) or not below 2^40, or sizes that are not those of
// nvmaxwell_gr_buffer_sizes for this chip and topology; BadTopology as nvmaxwell_gr_buffer_sizes.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_buffer_writes(const NvMaxwellChip& chip, const NvMaxwellGrTopology& topo,
                                                         const NvMaxwellGrBufferAddresses& va, const NvMaxwellGrBufferSizes& sizes,
                                                         NvMaxwellRegWrites* out);

// --- The MMIO patch list: {address, value} pairs, little endian, in a 4 KiB buffer (11.2). ---

inline constexpr uint32_t kGrPatchListBytes = 0x1000;

class NvMaxwellPatchList {
 public:
  // `buffer` is the CPU's view of the patch list (at least 8 bytes; the pairs it holds are size / 8).
  explicit NvMaxwellPatchList(ByteView buffer) : buffer_(buffer) {}

  // Appends one pair. OutOfMemory when the buffer is full (nothing written).
  [[nodiscard]] NvMaxwellStatus add(uint32_t address, uint32_t value);
  // Appends every write of `writes`; all or nothing: BadArgument for a masked write (a patch list replaces whole registers) or an address
  // that is not 4-byte aligned, OutOfMemory when they do not all fit, OutOfMemory for a list that overflowed when it was built.
  [[nodiscard]] NvMaxwellStatus add(const NvMaxwellRegWrites& writes);
  void clear() { count_ = 0; }

  uint32_t count() const { return count_; }
  uint32_t capacity() const { return static_cast<uint32_t>(buffer_.size() / 8 > 0xffffffffu ? 0xffffffffu : buffer_.size() / 8); }

 private:
  ByteView buffer_;
  uint32_t count_ = 0;
};

// --- The context image of a channel (11.2, 7.10) ---

inline constexpr uint32_t kGrContextHeaderBytes = 0x100;
inline constexpr uint32_t kGrContextMagic = 0x600dc0de;   // word 0xfc of the main image (NVIDIA firmware)
inline constexpr uint32_t kGrContextMagicOffset = 0xfc;

struct NvMaxwellGrContextParams {
  uint64_t patch_va = 0;        // the patch list's GPU virtual address (nouveau's firmware: 256-byte aligned)
  uint32_t patch_count = 0;     // pairs in it
  bool nouveau_firmware = false;
};

// Patches the header words of a context image: NVIDIA firmware 0x10 = pairs, 0x14 / 0x18 = patch list VA low / high, 0x1c = 1 (ZCULL mode
// no ctxsw), 0x20 = 0, 0x28 = 0, 0x2c = 0, 0xf4 = 0, 0xf8 = 0; nouveau's firmware 0x00 = pairs, 0x04 = VA >> 8. BadArgument for an image
// shorter than the 256-byte header, a VA not below 2^40, or (nouveau) a VA that is not 256-byte aligned; nothing is written then.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_context_header(ByteView context, const NvMaxwellGrContextParams& params);

// A new channel's context image: the golden image copied to the start of `context` (the rest left as it is), then the header patched.
// BadArgument for a golden image shorter than the header or longer than `context`, or the header's arguments; BadFirmware when, with
// NVIDIA's firmware, the golden image lacks the main-image magic at 0xfc. Nothing is written on failure.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_context_from_golden(ConstByteView golden, ByteView context, const NvMaxwellGrContextParams& params);

// The instance block's context pointer (11.2): +0x210 = pointer bits 31:12 | 4 (WFI mode, virtual), +0x214 = pointer bits 39:32. The pointer
// must be 4 KiB aligned and below 2^40, and the instance block at least 0x218 bytes (BadArgument, nothing written). Unbind writes both words 0.
inline constexpr uint32_t kInstanceGrContextLow = 0x210, kInstanceGrContextHigh = 0x214, kInstanceGrContextVirtualWfi = 4;
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_bind_context(ByteView instance, uint64_t context_va);
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_unbind_context(ByteView instance);

}  // namespace hardware::nv_maxwell
