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

// The GMU's private address space and the GMU firmware load (docs/Hardware/Qualcomm/AdrenoGmu.md sections 8.4 and 9.1):
//
// - IAdrenoGmuMemory: memory mapped into the GMU's own IOMMU stream at a given GMU address. The SMMU context bank of that stream belongs to the
//   system SMMU, which this unit does not drive; the family unit (or a SoC integration) implements the interface. The unit decides every
//   address itself, as section 9.1 lays them out.
// - AdrenoGmuBuffers: the per-generation buffers of section 9.1 (dummy, debug, icache, dcache, log, hfi) at their fixed addresses, the others
//   placed in the non-cached window 0x60000000 + 4 KiB .. 0x80000000, plus the memory an image asks for through PREALLOC blocks (section 8.4).
//   It also keeps the GmuLayout the image parser places blocks with, and the host view behind each of its buffers.
// - load_gmu_image(): writes a validated image into the ITCM and DTCM through the register window (one dword per register) and copies the
//   blocks that land in host-backed buffers into those buffers (section 8.4).
//
// Neither locks: the GMU instance owns them and runs them from its boot path only.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::adreno_gmu {

// Memory in the GMU's address space. Implemented by whoever drives the GMU's IOMMU stream (section 9.1).
class IAdrenoGmuMemory {
 public:
  // Write-combined CPU mapping, GMU read/write (buffers without a fixed address), or a privileged GMU mapping (the fixed-address buffers).
  enum class Access : uint8_t { WriteCombined, Privileged };
  struct Mapping {
    ByteView host;            // the CPU's view of the memory, zeroed
    uint32_t gmu_address = 0;
    uint32_t bytes = 0;
  };
  // Backs [gmu_address, gmu_address + bytes) with zeroed memory mapped at exactly that GMU address. `gmu_address` and `bytes` are multiples of
  // 4 KiB, bytes is non-zero and the range does not wrap. False: no memory, or the mapping failed (nothing is left mapped).
  [[nodiscard]] virtual bool map(uint32_t gmu_address, uint32_t bytes, Access access, Mapping* out) = 0;
  // Unmaps and frees a mapping that map() returned.
  virtual void unmap(const Mapping& mapping) = 0;

 protected:
  IAdrenoGmuMemory() = default;
  ~IAdrenoGmuMemory() = default;
};

class AdrenoGmuBuffers {
 public:
  enum Kind : uint8_t { kDummy, kDebug, kIcache, kDcache, kLog, kHfi, kKindCount };
  // The non-cached window buffers without a fixed address are placed in (section 9.1).
  static constexpr uint32_t kUncachedStart = 0x60000000u + 4096u;
  static constexpr uint32_t kUncachedEnd = 0x80000000u;
  static constexpr uint32_t kPage = 4096;
  static constexpr uint32_t kMaxRequests = AdrenoGmuImage::kMaxRequests;
  // The firmware log: Linux maps 16 KiB, KGSL 64 KiB (Hfi.md section 2). GENERAL_8 / PWR_COL_CP_MSG carry the size as (4 KiB units - 1) in
  // bits 7:0, so a log is 4 KiB to 1 MiB in whole pages.
  static constexpr uint32_t kLinuxLogBytes = 16 * 1024, kKgslLogBytes = 64 * 1024;
  static constexpr uint32_t kMaxLogBytes = 256 * kPage;
  // Extra buffers in the non-cached window (KGSL's virtual register bank, trace buffer; Hfi.md section 2).
  static constexpr uint32_t kMaxExtras = 16;

  enum class Status : uint8_t {
    Ok,
    NotGmu,         // the chip has no GMU firmware the host talks to (wrapper, RGMU): no buffers
    NoSpace,        // the non-cached window has no room left
    MapFailed,      // IAdrenoGmuMemory::map failed (out of memory)
    Overlap,        // a memory request overlaps a buffer that already exists, or the window bookkeeping refused it
    TooMany,        // more requests or buffers than this object keeps
    BadRequest,     // a request of 0 bytes, or one that wraps the 32-bit address space
  };

  AdrenoGmuBuffers() = default;
  AdrenoGmuBuffers(const AdrenoGmuBuffers&) = delete;
  AdrenoGmuBuffers& operator=(const AdrenoGmuBuffers&) = delete;
  ~AdrenoGmuBuffers() { release(); }

  // Allocates the buffers of section 9.1 for `chip`, in the order of its table, with a log of `log_bytes` (a multiple of 4 KiB up to 1 MiB, else
  // BadRequest). On failure everything mapped so far is unmapped again.
  [[nodiscard]] Status allocate(const ChipInfo& chip, PowerControl power, IAdrenoGmuMemory& memory, uint32_t log_bytes = kLinuxLogBytes);
  // Maps `bytes` (a non-zero multiple of 4 KiB) write-combined at the next free place of the non-cached window, after allocate(). The buffer stays
  // until unmap_extra() or release(). TooMany past kMaxExtras, BadRequest for a size that is not whole pages, NotGmu before allocate().
  [[nodiscard]] Status map_extra(uint32_t bytes, IAdrenoGmuMemory::Mapping* out);
  // Unmaps the extra buffer at `gmu_address`; false when there is none there.
  [[nodiscard]] bool unmap_extra(uint32_t gmu_address);
  uint32_t extra_count() const { return extra_count_; }
  // Backs every memory request of an image (rounded out to whole pages) at its exact address and adds it to the layout, so that
  // AdrenoGmuImage::revalidate() then finds a home for every block. Requests that the existing buffers already cover need nothing. On failure
  // the requests mapped by this call are unmapped again; earlier buffers stay.
  [[nodiscard]] Status back_requests(ArrayView<const AdrenoGmuImage::Request> requests);
  // Unmaps everything (also done by the destructor).
  void release();

  bool allocated() const { return memory_ != nullptr; }
  const GmuLayout& layout() const { return layout_; }
  bool has(Kind kind) const { return buffer_[kind].bytes != 0; }
  const IAdrenoGmuMemory::Mapping& buffer(Kind kind) const { return buffer_[kind]; }
  // The host view behind layout().buffers[index] (empty for an index past the layout's buffers).
  ByteView layout_view(uint32_t index) const { return index < layout_.buffer_count ? layout_view_[index] : ByteView(); }
  uint32_t request_count() const { return request_count_; }

 private:
  [[nodiscard]] Status map_fixed(Kind kind, uint32_t address, uint32_t bytes, bool in_layout);
  [[nodiscard]] Status map_anywhere(Kind kind, uint32_t bytes);
  [[nodiscard]] bool add_to_layout(const IAdrenoGmuMemory::Mapping& mapping);

  IAdrenoGmuMemory* memory_ = nullptr;
  IAdrenoGmuMemory::Mapping buffer_[kKindCount];
  IAdrenoGmuMemory::Mapping request_[kMaxRequests];
  uint32_t request_count_ = 0;
  IAdrenoGmuMemory::Mapping extra_[kMaxExtras];
  uint32_t extra_count_ = 0;
  GmuLayout layout_;
  ByteView layout_view_[GmuLayout::kMaxBuffers];
  // Records for every buffer, request and extra in the window, with room for the free ranges between them.
  static constexpr uint32_t kUncachedRecords = 2 * (kKindCount + kMaxRequests + kMaxExtras) + 1;
  RangeAllocator<kUncachedRecords> uncached_;
};

enum class GmuLoadStatus : uint8_t {
  Ok,
  NotParsed,     // the image was not parsed successfully, or not against this layout
  NoBacking,     // a block lands in a layout buffer this object has no host view for
};
const char* gmu_load_status_name(GmuLoadStatus status);

// Writes `image` into the GMU (section 8.4): ITCM blocks through CM3_ITCM_START + offset / 4, DTCM blocks through CM3_DTCM_START + offset / 4,
// one dword per register, in file order; blocks that land in a host-backed buffer are copied into it and cleaned to memory. The image must have
// been parsed (and, after back_requests(), revalidated) against `buffers.layout()`.
[[nodiscard]] GmuLoadStatus load_gmu_image(AdrenoGmuRegisterMap& map, const AdrenoGmuImage& image, const AdrenoGmuBuffers& buffers);
// The same for an image without host buffers (a raw ITCM image of the A630 family or the A612 RGMU), against the chip's bare layout.
[[nodiscard]] GmuLoadStatus load_gmu_image(AdrenoGmuRegisterMap& map, const AdrenoGmuImage& image, const GmuLayout& layout);

}  // namespace hardware::adreno_gmu
