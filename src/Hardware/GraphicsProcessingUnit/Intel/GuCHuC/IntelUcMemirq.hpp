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

// Memory-based interrupts, "memirq" (docs/Hardware/Intel/GuCHuC.SrIov.md 7). A VF of graphics IP 12.50 and later has no interrupt registers
// of its own, and the engines of a PF that runs with MSI-X report the same way: the hardware and the GuC write interrupt status into a
// 4 KiB page of uncached system memory that the GGTT maps, then raise the single interrupt.
//
//   page + 0x000  16 status bytes per unit (unit = the source's bit in the GT interrupt dwords): 0xFF where that vector bit fired
//   page + 0x400  one source byte per unit: 0xFF while the unit has status pending
//   page + 0x440  the enable mask the engines load into RING_IMR (GT_MI_USER_INTERRUPT only; the GuC does not read it)
//
// With MSI-X there is one page per engine instance (the engine of instance n reports into page n); the GuCs always report into page 0, the
// primary GuC as unit 25 and the media GuC as unit 24.
//
// UcMemirq owns the pages of one tile (shared by its primary and media GT). It gives the addresses the engines' context images and the GuC
// self-config KLVs need (7.2), writes those LRC dwords (uc_memirq_program_lrc), and reads and clears the reports (7.3): every byte is taken
// with one atomic read-and-clear, so two CPUs scanning the same page never both act on one report. A non-zero byte other than 0xFF is
// counted as unexpected and still treated as set. Software interrupt 0 of a GuC ("this VF was migrated", 9) stays set until the GuC's
// handler has consumed it (guc_handled), so that recovery_pending() cannot miss it.
//
// Threads: init()/relocate()/release() on the owner's worker while no interrupt is handled; the handling calls from any CPU at any time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

// --- 7.1 Page layout
inline constexpr uint32_t kMemirqPageBytes = 4096;
inline constexpr uint32_t kMemirqStatusOffset = 0x000;
inline constexpr uint32_t kMemirqStatusUnitBytes = 16;
inline constexpr uint32_t kMemirqSourceOffset = 0x400;
inline constexpr uint32_t kMemirqEnableOffset = 0x440;
inline constexpr uint32_t kMemirqUnits = 64;          // 0x400 / 16 status units, 0x40 source bytes
inline constexpr uint8_t kMemirqUnitGuc = 25;         // the primary GT's GuC
inline constexpr uint8_t kMemirqUnitMediaGuc = 24;    // the media GT's GuC
inline constexpr uint32_t kMemirqMaxPages = 16;       // MSI-X: one page per engine instance
inline constexpr uint8_t kMemirqSet = 0xFF;
// The enable mask xe loads into the engines' RING_IMR: GT_MI_USER_INTERRUPT (bit 0), the only engine interrupt the driver uses.
inline constexpr uint32_t kMemirqEngineUserInterrupt = 1u << 0;
static_assert(kMemirqStatusOffset + kMemirqUnits * kMemirqStatusUnitBytes == kMemirqSourceOffset, "status units end where the sources begin");
static_assert(kMemirqSourceOffset + kMemirqUnits == kMemirqEnableOffset, "source bytes end where the enable mask begins");

// Where memirq is used (xe): graphics IP 12.50 and later, inside a VF (engines and GuC) or on a PF that runs with MSI-X (engines only; the
// PF's GuC keeps its interrupt registers).
constexpr bool uc_has_memirq(const UcPlatform& p) { return p.graphics_ip >= 1250; }
constexpr bool uc_engines_use_memirq(const UcPlatform& p, bool msix) { return uc_has_memirq(p) && (p.virtual_function || msix); }
constexpr bool uc_guc_uses_memirq(const UcPlatform& p) { return uc_has_memirq(p) && p.virtual_function; }
constexpr uint8_t uc_memirq_guc_unit(const UcPlatform& p) { return p.media_gt ? kMemirqUnitMediaGuc : kMemirqUnitGuc; }

// --- 7.2 step 1: the memirq dwords of an engine's logical ring context, counted from the start of its register state.
//   0x50  MI_LOAD_REGISTER_MEM (GGTT, CS MMIO relative) RING_IMR <- [enable mask]          (4 dwords, 0x50..0x53)
//   0x55  MI_LOAD_REGISTER_IMM (CS MMIO relative, force posted) of 2 registers, 3 with MSI-X:
//         RING_INT_STATUS_RPT_PTR <- status page, RING_INT_SRC_RPT_PTR <- source page,      (0x56..0x59)
//         with MSI-X CS_INT_VEC <- vector << 16 | vector                                     (0x5a, 0x5b)
inline constexpr uint32_t kMemirqLrcMaskDword = 0x50;
inline constexpr uint32_t kMemirqLrcReportDword = 0x55;
inline constexpr uint32_t kMemirqLrcVectorDword = 0x5a;
inline constexpr uint32_t kMemirqLrcEnd = 0x5c;            // one past the last dword written with MSI-X
inline constexpr uint32_t kMemirqLrcEndNoMsix = 0x5a;      // without
// Engine registers, relative to the engine's MMIO base (the commands set "add CS MMIO start offset").
inline constexpr uint32_t kRingIntSrcRptPtr = 0xa4;
inline constexpr uint32_t kRingImr = 0xa8;
inline constexpr uint32_t kRingIntStatusRptPtr = 0xac;
inline constexpr uint32_t kCsIntVec = 0x1b8;
// MI command headers (the per-generation command companions): opcode in 28:23, dword length (total - 2) in 7:0.
inline constexpr uint32_t kMiLoadRegisterMem = 41u << 23 | (4 - 2);
inline constexpr uint32_t kMiLoadRegisterImm = 34u << 23;
inline constexpr uint32_t kMiLrmUseGgtt = 1u << 22;
inline constexpr uint32_t kMiLriLrmCsMmio = 1u << 19;
inline constexpr uint32_t kMiLriForcePosted = 1u << 12;
constexpr uint32_t uc_mi_lri_header(uint32_t registers) { return kMiLoadRegisterImm | (2 * registers + 1 - 2); }

struct UcMemirqLrc {
  uint64_t enable_ggtt = 0;     // the enable mask (page 0 + 0x440)
  uint64_t status_ggtt = 0;     // the engine's status page (the engine adds its unit)
  uint64_t source_ggtt = 0;     // the engine's source bytes
  bool msix = false;
  uint16_t vector = 0;          // MSI-X vector of the engine
};
// Writes the dwords of the table above into `regs` (the context's register state). Again after a migration moved the GGTT (9.2 step 5).
// False, with nothing written, when `regs` is too short or an address does not fit the 32-bit register it is loaded into.
[[nodiscard]] bool uc_memirq_program_lrc(ArrayView<uint32_t> regs, const UcMemirqLrc& lrc);

enum class UcMemirqStatus : uint8_t {
  Ok,
  NotReady,      // init() has not run or failed
  BadArgument,   // no pages, too many, or a page/unit out of range
  OutOfMemory,   // no GGTT memory inside the range
  Transport,     // a SELF_CFG exchange failed (the reply holds the details)
  Refused,       // the GuC did not take the key (DATA0 is not 1)
};
const char* uc_memirq_status_name(UcMemirqStatus status);

// The engines' interrupts found by handle_engines(): the unit's status vector (bit n = status byte n). Interrupt path.
class IUcMemirqEngines {
 public:
  virtual void on_engine_interrupt(uint32_t page, uint8_t unit, uint16_t vector) = 0;

 protected:
  ~IUcMemirqEngines() = default;
};

class UcMemirq {
 public:
  explicit UcMemirq(IUcGgtt& ggtt) : ggtt_(ggtt) {}
  UcMemirq(const UcMemirq&) = delete;
  UcMemirq& operator=(const UcMemirq&) = delete;

  // `pages` zeroed pages (1, or the number of engine instances with MSI-X) inside [floor, top) of the GGTT, the enable mask clear.
  [[nodiscard]] UcMemirqStatus init(uint32_t pages, uint64_t floor, uint64_t top);
  // 9.2 step 5: the VF's GGTT range moved. When the pages lie outside [floor, top), they are given back and new zeroed ones taken inside
  // it (the enable mask is kept); `moved` says whether that happened. The GuCs must then be registered again and the engines' context
  // images programmed again.
  [[nodiscard]] UcMemirqStatus relocate(uint64_t floor, uint64_t top, bool* moved);
  void release();

  bool valid() const { return block_.valid(); }
  uint32_t pages() const { return pages_; }
  // The mask at 0x440: GT_MI_USER_INTERRUPT when enabled, 0 when not (xe's "reset" and "postinstall").
  void set_enabled(bool enabled);
  bool enabled() const;

  uint64_t enable_ggtt() const { return block_.ggtt() + kMemirqEnableOffset; }
  uint64_t status_ggtt(uint32_t page) const { return block_.ggtt() + uint64_t{page} * kMemirqPageBytes + kMemirqStatusOffset; }
  uint64_t source_ggtt(uint32_t page) const { return block_.ggtt() + uint64_t{page} * kMemirqPageBytes + kMemirqSourceOffset; }
  // The exact slots of a GuC (page 0): the GuC adds nothing on its own.
  uint64_t guc_status_ggtt(uint8_t unit) const { return status_ggtt(0) + uint64_t{unit} * kMemirqStatusUnitBytes; }
  uint64_t guc_source_ggtt(uint8_t unit) const { return source_ggtt(0) + unit; }
  // The pointers for an engine that reports into `page`.
  UcMemirqLrc engine_lrc(uint32_t page, bool msix, uint16_t vector) const;

  // 7.2 step 2: HOST2GUC_SELF_CFG of 0x0901 (source slot) then 0x0900 (status slot) for the GuC of `platform`'s GT, over MMIO.
  [[nodiscard]] UcMemirqStatus register_guc(UcMmioTransport& mmio, const UcPlatform& platform, UcMmioReply* reply);

  // --- 7.3 Handling
  // Engines: every unit in `units` (bit n = unit n) of `page` whose source byte is set: the byte cleared, the unit's status bytes read and
  // cleared, and the vector given to `sink`. Returns the number of units that fired.
  uint32_t handle_engines(uint32_t page, uint64_t units, IUcMemirqEngines& sink);
  // The GuC of `platform`'s GT: true when its source byte was set (now cleared), with its vector. GUC2HOST is always in it (the ring is
  // drained whenever the GuC unit fired); software interrupt 0 is reported but left set until guc_handled().
  [[nodiscard]] bool take_guc(const UcPlatform& platform, uint16_t* vector);
  // After the GuC's handler ran on `vector`: clears software interrupt 0 when it was in it.
  void guc_handled(const UcPlatform& platform, uint16_t vector);
  // Software interrupt 0 of the GuC is still set: a migration recovery is pending (9).
  bool guc_migration_pending(const UcPlatform& platform) const;

  // The parts on their own.
  [[nodiscard]] bool take_source(uint32_t page, uint8_t unit);
  // The unit's vector; every set byte is cleared except those in `keep`.
  [[nodiscard]] uint16_t take_status(uint32_t page, uint8_t unit, uint16_t keep);
  void clear_status(uint32_t page, uint8_t unit, uint16_t bits);
  bool status_set(uint32_t page, uint8_t unit, uint8_t bit) const;

  // Non-zero bytes that were not 0xFF (logged by xe; treated as set).
  uint64_t unexpected() const { return __atomic_load_n(&unexpected_, __ATOMIC_RELAXED); }

 private:
  bool slot_valid(uint32_t page, uint8_t unit) const { return block_.valid() && page < pages_ && unit < kMemirqUnits; }
  // Reads and clears the bytes of `mask` (one byte lane per 0xFF) in dword `index`; returns the old dword masked.
  uint32_t take_bytes(uint64_t index, uint32_t mask);
  void count_unexpected(uint32_t bytes, uint32_t mask);

  IUcGgtt& ggtt_;
  UcGgttAllocation block_;
  UcSharedDwords words_;
  uint32_t pages_ = 0;
  uint64_t unexpected_ = 0;
};

}  // namespace hardware::intel_uc
