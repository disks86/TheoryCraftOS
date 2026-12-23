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
// Interrupts of an Xe2/Xe3 device through the interrupt registers (docs/Hardware/Intel/Xe2Xe3.md 14.1 to 14.4): the reset before the
// handler is installed, the post-install enables, the engine and GuC interrupt enables of each GT, and the handler that walks the
// master, tile and GT words with the selector/identity handshake and dispatches every source by class and instance.
//
// With MSI-X the engine interrupts are memory-based instead (14.4 last paragraph, 14.6); that path is J6.
//
// The handler is the fast routine of 3.11: it only reads and writes registers and counts with atomics; every source is handed to an
// IXe2InterruptSink, whose methods run in interrupt context too (they record and signal deferred work). The identity poll of 14.4
// step 3 is bounded by the time source's clock (100 us, read with now_us, never delay_us) and by a read count, so it also ends where
// the clock does not move. With no interrupt line the driver calls handle() from its wait loops (polling).
//
// The parts of 14.4 that belong to other items arrive at the sink: hardware errors (bits 28:26, 14.5), the CSC HECI interrupt, the
// display, I2C, the system controller and MERT (bit 13). The G-unit miscellaneous identity is read and acknowledged here (step 5).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"

namespace hardware::intel_xe2 {

// 14.1 per-engine bits.
inline constexpr uint16_t kIrqUser = 1u << 0;
inline constexpr uint16_t kIrqComputeWalker = 1u << 2;
inline constexpr uint16_t kIrqCsError = 1u << 3;
inline constexpr uint16_t kIrqFlushComplete = 1u << 4;
inline constexpr uint16_t kIrqContextSwitch = 1u << 8;
inline constexpr uint16_t kIrqSemaphoreWait = 1u << 11;
inline constexpr uint16_t kIrqGucToHost = 1u << 15;
inline constexpr uint16_t kIrqGscErComplete = 1u << 5;
inline constexpr uint16_t kIrqHeci1 = 1u << 14;           // the GSC HECI interface-1 interrupt (interface n: bit 15 - n)
inline constexpr uint16_t kIrqKcr = (1u << 1) | (1u << 2) | (1u << 3);

inline constexpr uint32_t kIrqUnitMask = 0x4;             // the PCU and G-unit miscellaneous blocks: mask at +4,
inline constexpr uint32_t kIrqUnitIdentity = 0x8;         //   identity (write 1 to clear) at +8,
inline constexpr uint32_t kIrqUnitEnable = 0xC;           //   enable at +0xC
inline constexpr uint32_t kErrorIrqShift = 26;            // GFX_MSTR_IRQ bits 28:26: correctable, non-fatal, fatal
inline constexpr uint32_t kErrorIrqMask = 0x7u << kErrorIrqShift;
inline constexpr uint32_t kCscHeciIrq = 1u << 10;         // Battlemage CSC HECI interface 1 (interface n: bit 9 + n)
inline constexpr uint64_t kIdentityTimeoutUs = 100;
inline constexpr uint32_t kIdentityMaxReads = 4096;

// The sets of 14.3.
struct Xe2IrqEnables {
  uint16_t common = 0;          // E: user interrupt and flush complete
  uint16_t render_compute = 0;  // E, plus the compute-walker bit on 35.11 without MSI-X
};
Xe2IrqEnables irq_enables(uint16_t graphics_version, bool msix);

// The sources of 14.4 step 4 and 5.
enum class Xe2IrqOther : uint8_t { GscProxy, Kcr };
enum class Xe2Tile0Source : uint8_t { CscHeci, Display, I2c, SystemController, Mert };

class IXe2InterruptSink {
 public:
  // An engine interrupt (`bits` are the per-engine bits of 14.1). Interrupt context.
  virtual void engine_interrupt(EngineId engine, uint16_t bits) = 0;
  // The GuC of a GT (bit 15: a GuC-to-host message).
  virtual void guc_interrupt(Gt gt, uint16_t bits) = 0;
  // The GSC proxy (HECI2) and the content-protection unit (KCR), both of the media GT.
  virtual void other_interrupt(Xe2IrqOther source, uint16_t bits) = 0;
  // Hardware-error severities (GFX_MSTR_IRQ bits 28:26 as read, shifted down: bit 0 correctable, 1 non-fatal, 2 fatal; 14.5).
  virtual void hardware_error(uint32_t severities) = 0;
  // Sources of tile 0 handled by other parts of the driver.
  virtual void tile0_interrupt(Xe2Tile0Source source) = 0;
  // The G-unit miscellaneous identity bits (bit 27: GSE, the ACPI opregion event), already acknowledged.
  virtual void gunit_misc_interrupt(uint32_t identity) = 0;
  // An identity this unit does not know (counted as well).
  virtual void unknown_identity(uint32_t word, uint32_t identity) = 0;

 protected:
  ~IXe2InterruptSink() = default;
};

// The engine an identity's class and instance name (14.4 step 4); false for the "other" class and unknown pairs. Class 4 instance 6
// is the GSC engine.
[[nodiscard]] bool engine_of_identity(uint32_t engine_class, uint32_t instance, EngineId* out);

// 14.1: the GT_INTR_DW word and bit of an engine (word 0: rcs0, ccs, bcs, GuCs, GSC; word 1: vcs, vecs).
struct Xe2IrqBit {
  uint8_t word = 0;
  uint8_t bit = 0;
};
Xe2IrqBit engine_irq_bit(EngineId id);

class IntelXe2Interrupts {
 public:
  // `engines`: the engines of both GTs from the fuses (7.4). `pxp`: protected content is in use (1.5).
  IntelXe2Interrupts(IntelXe2Mmio& mmio, driver::ITimeSource& time, uint16_t graphics_version, EngineMask engines, bool pxp,
                     bool msix);
  IntelXe2Interrupts(const IntelXe2Interrupts&) = delete;
  IntelXe2Interrupts& operator=(const IntelXe2Interrupts&) = delete;

  // 14.2 steps 1 to 3 (also at suspend and before the handler is removed).
  void reset();
  // 14.2 step 5, without the display interrupts (the display unit's): GSE unmasked and enabled, then the master enable.
  void post_install();
  // 14.3 for one GT, and the GuC interrupt of that GT.
  void enable_engines(Gt gt);
  void enable_guc(Gt gt);

  // 14.4: the whole handler. False when nothing was pending (the interrupt was not this device's), and when another core is inside
  // the handler at that moment (it handles what is pending: the selector/identity handshake must not interleave).
  bool handle(IXe2InterruptSink& sink);

  uint32_t identity_timeouts() const { return __atomic_load_n(&identity_timeouts_, __ATOMIC_RELAXED); }
  uint32_t unknown_identities() const { return __atomic_load_n(&unknown_identities_, __ATOMIC_RELAXED); }
  uint32_t dead_reads() const { return __atomic_load_n(&dead_reads_, __ATOMIC_RELAXED); }

 private:
  void reset_unit(uint32_t base);
  bool handle_locked(IXe2InterruptSink& sink);
  void handle_word(uint32_t word, IXe2InterruptSink& sink);
  void dispatch(uint32_t word, uint32_t identity, IXe2InterruptSink& sink);
  bool has(EngineId id) const { return (engines_ & engine_bit(id)) != 0; }
  bool has_pair(EngineId a, EngineId b) const { return has(a) || has(b); }

  IntelXe2Mmio& mmio_;
  driver::ITimeSource& time_;
  const EngineMask engines_;
  const bool pxp_;
  const Xe2IrqEnables enables_;
  bool busy_ = false;   // one handler at a time (interrupt routine and polling wait loops)
  uint32_t identity_timeouts_ = 0;
  uint32_t unknown_identities_ = 0;
  uint32_t dead_reads_ = 0;
};

}  // namespace hardware::intel_xe2
