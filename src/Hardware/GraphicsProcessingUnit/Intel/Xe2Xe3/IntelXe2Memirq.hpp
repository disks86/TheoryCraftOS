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

// Memory-based interrupt pages of one tile (docs/Hardware/Intel/Xe2Xe3.md 14.6), over the wave 1 page owner intel_uc::UcMemirq
// (GuCHuC.SrIov.md 7), which holds the pages, the byte-wise atomic take-and-clear and the GuC self-configuration keys.
//
// This class adds the family's rules:
//   - the page count: one page without MSI-X, the highest engine instance + 1 with MSI-X;
//   - the source (unit) of each engine: its bit in the GT interrupt words (rcs0 0, ccs n 4 + n, bcs n 15 - n, bcs8 23, vcs n 32 + n,
//     vecs n 63 - n); with MSI-X the source of instance 0 of its class on page `instance` (engines of different classes with the same
//     instance share a page); the GuCs at 25 (primary) and 24 (media) on page 0;
//   - the context-image pointers of each engine (Xe2ContextSetup's memory-interrupt fields; IntelXe2Context writes the dwords);
//   - the enable mask (bit 0 while interrupts are enabled);
//   - the handler: every engine whose source byte is set has its byte cleared and its user interrupt reported; every GuC whose byte is
//     set is reported with its vector (GuC-to-host always in it), and its software interrupt 0 is cleared after the report.
//
// Threading: init() and release() while no interrupt is handled; handle() from any core at any time (each byte is taken once, by one
// atomic read-and-clear in UcMemirq), set_enabled() from the owner's reset and post-install.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMemirq.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Context.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint8_t kMemirqUnitGuc = intel_uc::kMemirqUnitGuc;            // 25
inline constexpr uint8_t kMemirqUnitMediaGuc = intel_uc::kMemirqUnitMediaGuc;  // 24
static_assert(kMemirqUnitGuc == 25 && kMemirqUnitMediaGuc == 24, "14.6: the GuC sources");

// The source number of an engine: its bit in GT_INTR_DW(0) (0 to 31) or 32 + its bit in GT_INTR_DW(1) (14.6). With MSI-X, that of
// instance 0 of its class. The GSC engine (class "other") is not in 14.6's list: it keeps its bit (31) either way (status file).
uint8_t memirq_source(EngineId id, bool msix);
// The page an engine reports into: 0 without MSI-X, its instance with MSI-X.
uint32_t memirq_page(EngineId id, bool msix);
// The pages a tile needs for `engines`: 1 without MSI-X, highest instance + 1 with it. 0 for no engines with MSI-X.
uint32_t memirq_pages(EngineMask engines, bool msix);

class IntelXe2Memirq {
 public:
  // `engines`: the fused engines of both GTs (7.4). `media_gt`: the tile has a media GT (its GuC is handled too).
  IntelXe2Memirq(intel_uc::IUcGgtt& ggtt, EngineMask engines, bool msix, bool media_gt);
  IntelXe2Memirq(const IntelXe2Memirq&) = delete;
  IntelXe2Memirq& operator=(const IntelXe2Memirq&) = delete;

  // Allocates the zeroed pages (uncached system memory in the GGTT, inside [floor, top)), the enable mask clear.
  [[nodiscard]] intel_uc::UcMemirqStatus init(uint64_t floor, uint64_t top);
  void release() { memirq_.release(); }
  bool valid() const { return memirq_.valid(); }
  uint32_t pages() const { return pages_; }
  bool msix() const { return msix_; }

  // The enable mask at page 0 + 0x440: bit 0 (user interrupt) while enabled, 0 while disabled (interrupt reset and post-install).
  void set_enabled(bool enabled) { memirq_.set_enabled(enabled); }
  bool enabled() const { return memirq_.enabled(); }

  // Fills the memory-interrupt fields of `setup` for `id`'s context image (10.3): enable-mask, status-area and source-area addresses
  // of the engine's page, MSI-X and `vector` (with MSI-X: 1 is the default for engine contexts, 0 is the GuCs'). False, with `setup`
  // unchanged, when the pages are not allocated, `id` is not fused in, or an address does not fit the 32-bit report registers.
  [[nodiscard]] bool context_setup(EngineId id, uint16_t vector, Xe2ContextSetup* setup) const;

  // The two GuC addresses of 14.6 (key 0x0901: its source byte in page 0; key 0x0900: its status slot).
  uint64_t guc_source_ggtt(Gt gt) const { return memirq_.guc_source_ggtt(guc_unit(gt)); }
  uint64_t guc_status_ggtt(Gt gt) const { return memirq_.guc_status_ggtt(guc_unit(gt)); }
  // Gives a GT's GuC its two addresses through its self-configuration interface (after every GuC load).
  [[nodiscard]] intel_uc::UcMemirqStatus register_guc(intel_uc::UcMmioTransport& transport, Gt gt, intel_uc::UcMmioReply* reply);

  // Handling a vector (14.6): every engine, then every GuC. Returns the number of sources that fired.
  uint32_t handle(IXe2InterruptSink& sink);

  // Non-zero bytes other than 0xFF ("unexpected"; still treated as set).
  uint64_t unexpected() const { return memirq_.unexpected(); }

 private:
  struct Slot {
    EngineId engine;
    uint8_t page;
    uint8_t unit;
  };
  static uint8_t guc_unit(Gt gt) { return gt == Gt::Media ? kMemirqUnitMediaGuc : kMemirqUnitGuc; }
  static intel_uc::UcPlatform guc_platform(Gt gt);

  intel_uc::UcMemirq memirq_;
  const EngineMask engines_;
  const bool msix_;
  const bool media_gt_;
  const uint32_t pages_;
  Slot slots_[kEngineCount] = {};   // the fused engines, in EngineId order
  uint32_t slot_count_ = 0;
};

}  // namespace hardware::intel_xe2
