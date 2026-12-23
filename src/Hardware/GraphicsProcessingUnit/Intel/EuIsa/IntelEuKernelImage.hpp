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

// The kernel binary (docs/Hardware/Intel/ExecutionUnitIsa.md section 10; checklist item J2).
//
// One binary holds one or more entry points (a fragment shader's SIMD8, SIMD16 and SIMD32 kernels, or one compute kernel), each starting on
// a 64-byte boundary (the kernel start pointer has no low 6 bits) and each a multiple of 16 bytes (compact_program pads it). The bytes
// between entries are zero and never executed (every kernel ends with its EOT). finish() appends the padding the instruction prefetch
// reads past the last kernel, so that the buffer the binary is copied into covers it. Relocatable constants (32-bit MOV immediates that
// hold the placeholder) are listed by their offset in the binary and patched at upload time with patch().
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuAssembler.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_eu {

inline constexpr uint32_t kKernelStartAlignment = 64;
// Bytes the EUs may fetch past the end of a kernel: "up to 56 cachelines (3584b)" (Bspec 56653 as quoted by Mesa's anv driver). No
// source gives a different amount for other generations; this unit uses it for all of them (status file, open gaps).
inline constexpr uint32_t kInstructionPrefetchBytes = 3584;

enum class KernelImageStatus : uint8_t {
  Ok,
  BadKernel,          // empty, not a multiple of 16 bytes, or a relocation outside it
  DuplicateEntry,     // an entry id given twice
  Finished,           // add() after finish(), or finish() twice
  TooLarge,           // past 4 GiB
  OutOfMemory,
};
const char* kernel_image_status_name(KernelImageStatus status);

struct KernelEntry {
  uint32_t id = 0;       // the caller's name for it (the SIMD width of a fragment kernel, say)
  uint32_t offset = 0;   // from the start of the binary; a multiple of 64
  uint32_t bytes = 0;    // the kernel's size, a multiple of 16
  constexpr bool operator==(const KernelEntry&) const = default;
};

class KernelImage {
 public:
  explicit KernelImage(allocators::IAllocator& allocator) : bytes_(allocator), entries_(allocator), relocations_(allocator) {}

  // Appends a kernel at the next 64-byte boundary. `relocations` are offsets inside the kernel.
  [[nodiscard]] KernelImageStatus add(uint32_t entry_id, ArrayView<const uint64_t> qwords, ArrayView<const Relocation> relocations);
  [[nodiscard]] KernelImageStatus add(uint32_t entry_id, const AssembledKernel& kernel) {
    return add(entry_id, kernel.qwords.view(), kernel.relocations.view());
  }
  // Appends `prefetch_padding` zero bytes after the last kernel (rounded up to 64). No add() after it.
  [[nodiscard]] KernelImageStatus finish(uint32_t prefetch_padding = kInstructionPrefetchBytes);

  [[nodiscard]] Optional<KernelEntry> entry(uint32_t entry_id) const;
  ArrayView<const KernelEntry> entries() const { return entries_.view(); }
  // Offsets from the start of the binary.
  ArrayView<const Relocation> relocations() const { return relocations_.view(); }
  ConstByteView bytes() const { return bytes_.view(); }
  // The end of the last kernel (without the prefetch padding).
  uint32_t code_bytes() const { return code_bytes_; }
  bool finished() const { return finished_; }

  // Writes `value` into every place of relocation `id` in `image` (a copy of bytes(), where the binary was uploaded). Returns how many
  // places were patched; 0 when `image` is shorter than the binary or `id` has none.
  [[nodiscard]] uint32_t patch(ByteView image, uint32_t id, uint32_t value) const;

 private:
  ByteBuffer bytes_;
  List<KernelEntry> entries_;
  List<Relocation> relocations_;
  uint32_t code_bytes_ = 0;
  bool finished_ = false;
};

}  // namespace hardware::intel_eu
