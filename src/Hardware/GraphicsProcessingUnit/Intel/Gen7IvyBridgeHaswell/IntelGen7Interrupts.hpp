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

// The interrupt tree of Ivy Bridge, Haswell and Bay Trail (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 14): reset of every
// register set, the GT and PM masks and enables, the per-engine user-interrupt waiters, and the handler.
//
// Two ways to run the handler:
//  - With the DisplayLegacy unit (the usual case): its DisplayInterrupts owns the master enable (DEIER bit 31, VLV_MASTER_IER), the
//    display and PCH sets, and calls gt_interrupt() at the handler step where the GT is serviced. gt_interrupt() reads and acknowledges
//    GTIIR and GEN6_PMIIR.
//  - Standalone (`own_tree`: a board without display outputs, section 1's Quanta board, or a driver started without its display):
//    this class resets and enables the master and the display sets itself and handle() is the whole handler of section 14, in the
//    document's order (display events are only acknowledged: nothing enables them here).
// The owner changes at run time (give_tree_to_display / take_tree_back): the unit starts standalone and hands the tree to DisplayLegacy
// once the display's bring-up installed its interrupts (IntelGen7Display), and takes it back whenever they are uninstalled.
//
// Contexts. handle() and gt_interrupt() run in the interrupt routine. Because of the Gen7 concurrent-MMIO quirk every register access
// takes the lock of IntelGen7SerializedBar, which a thread on the same core may hold: the routine therefore uses only the try_ forms.
// When one fails the routine stops where it is, keeps what it has read, and leaves the rest of the handler to the thread half
// (take_events()), which finishes it from the same step with waiting accesses (so the master enable switched off at step 1 is always
// switched on again). The thread half and the routine never run the handler at the same time (an atomic owner flag; a routine that finds
// it taken asks the thread half for one more pass). Events are collected in atomics and taken by the thread half, which wakes waiters,
// starts the parity procedure (run_parity()) and the RPS work.
//
// Registers both sides write: PMIMR (the routine masks fired RPS events until the RPS work has run, the thread unmasks them and keeps
// the VEBOX user bit for its waiters) is written from an atomic shadow; a writer changes the shadow, writes the register from it and
// writes again if the shadow changed meanwhile, so the last write always carries the newest value. GTIMR, GTIER, PMIER and RING_IMR
// are written by threads only, under one mutex (which also serializes the parity procedure's GTIMR read-modify-write).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Parity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Serialized.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::intel_gen7 {

// The register sets of section 14 that are not in the generated table (the display and PCH sets, the Bay Trail display set's mask).
namespace irq {
inline constexpr uint32_t kDeisr = 0x44000, kDeimr = 0x44004, kDeiir = 0x44008, kDeier = 0x4400c;
inline constexpr uint32_t kSdeisr = 0xc4000, kSdeimr = 0xc4004, kSdeiir = 0xc4008, kSdeier = 0xc400c;
inline constexpr uint32_t kVlvImr = 0x1820a8, kVlvIsr = 0x1820ac;
inline constexpr uint32_t kMasterEnable = 1u << 31;   // DEIER bit 31, VLV_MASTER_IER bit 31
// GTIIR bits (the engine's RING_IMR uses the same positions).
inline constexpr uint32_t kGtRenderUser = 1u << 0, kGtRenderError = 1u << 3;
inline constexpr uint32_t kGtVideoUser = 1u << 12, kGtVideoError = 1u << 15;
inline constexpr uint32_t kGtBlitterUser = 1u << 22, kGtBlitterError = 1u << 25;
// GEN6_PMIIR bits besides the RPS events (intel_mem::kPm*): Haswell's VEBOX.
inline constexpr uint32_t kPmVeboxUser = 1u << 10, kPmVeboxError = 1u << 12;
}  // namespace irq

// The register access of the handler: try_ forms for the interrupt routine (false: nothing accessed), waiting forms for threads.
class IIntelGen7IrqBar {
 public:
  [[nodiscard]] virtual bool try_read32(uint32_t offset, uint32_t* value) = 0;
  [[nodiscard]] virtual bool try_write32(uint32_t offset, uint32_t value) = 0;
  virtual uint32_t read32(uint32_t offset) = 0;
  virtual void write32(uint32_t offset, uint32_t value) = 0;

 protected:
  ~IIntelGen7IrqBar() = default;
};

// The driver's form: the unit's serialized BAR 0 (registers of section 14 are outside the forcewake wells).
class IntelGen7SerializedIrqBar final : public IIntelGen7IrqBar {
 public:
  explicit IntelGen7SerializedIrqBar(IntelGen7SerializedBar& bar) : bar_(bar) {}
  bool try_read32(uint32_t offset, uint32_t* value) override { return bar_.try_read32(offset, value); }
  bool try_write32(uint32_t offset, uint32_t value) override { return bar_.try_write32(offset, value); }
  uint32_t read32(uint32_t offset) override { return bar_.read32(offset); }
  void write32(uint32_t offset, uint32_t value) override { bar_.write32(offset, value); }

 private:
  IntelGen7SerializedBar& bar_;
};

struct Gen7InterruptConfig {
  // Standalone: this object owns the master enable and the display sets, and handle() is the handler (see the top of the file).
  bool own_tree = false;
  // Ivy Bridge with a PCH (standalone only): the handler saves SDEIER, writes 0 to it and restores it at the end (section 14 step 1).
  bool pch = false;
};

// What the interrupt routine collected since the last take_events().
struct Gen7InterruptEvents {
  uint16_t engine[kEngineCount] = {};   // intel_mem::kEventUser / kEventError, indexed by Engine
  uint32_t parity = 0;                  // GTIIR parity bits of this chip: give them to run_parity()
  uint16_t rps = 0;                     // intel_mem::kPm* RPS events (masked in PMIMR until rps_work_done())
  uint32_t display = 0;                 // standalone: DEIIR (Bay Trail: VLV_IIR) bits acknowledged with no display to hand them to
  uint32_t deferred = 0;                // handler passes (or parts of one) the thread half had to finish
  bool dead = false;                    // a register read all-ones: the device does not answer
  [[nodiscard]] bool any() const;
};

class IntelGen7Interrupts final : public intel_display_legacy::IGtInterrupts {
 public:
  // `bar` reaches the registers of section 14; `engines` the engines' RING_IMR (through the uncore: forcewake per access).
  IntelGen7Interrupts(IIntelGen7IrqBar& bar, IIntelGen7Mmio& engines, const Gen7Variant& variant, const Gen7InterruptConfig& config);
  IntelGen7Interrupts(const IntelGen7Interrupts&) = delete;
  IntelGen7Interrupts& operator=(const IntelGen7Interrupts&) = delete;

  // Setup step 1: standalone, the master off first (DEIER = 0 / VLV_MASTER_IER = 0) and the display sets (DE, the PCH set when
  // configured, Bay Trail's VLV set); always the GT and PM sets: IMR all-ones, IER 0, IIR all-ones twice with a read of IIR in between.
  // Anything the routine collected and a handler pass left unfinished are dropped. Waiter counts are kept (enable() applies them).
  // Dead if GTIIR reads all-ones.
  [[nodiscard]] intel_mem::MemStatus reset();
  // Setup steps 2 to 5: GTIMR all-ones but the parity bits, GTIER parity | the engines' user bits; PMIMR all-ones, PMIER the VEBOX user
  // bit (Haswell) and the enabled RPS events (unmasked unless waiting for the RPS work); then for every engine RING_IMR written and
  // read back, and the user bit unmasked for engines with waiters; standalone, the master enable last. Dead if GTIIR reads all-ones;
  // NoWake if an engine's RING_IMR could not be reached.
  [[nodiscard]] intel_mem::MemStatus enable();

  // Standalone: the handler of section 14 (interrupt routine). True if the device had something (or the thread half must finish).
  [[nodiscard]] bool handle();
  // With DisplayLegacy: its handler's GT step (interrupt routine): GTIIR, then GEN6_PMIIR, each read and acknowledged.
  bool gt_interrupt(uint32_t value) override;

  // Thread half: finishes what the routine left (waiting accesses), then hands over the collected events and clears them.
  [[nodiscard]] Gen7InterruptEvents take_events();

  // Step 4: someone waits for the engine's user interrupt. The first waiter writes RING_IMR = ~(user bit) (render: the parity bits
  // unmasked too), reads it back, then unmasks the engine's bit in GTIMR (VEBOX: PMIMR bit 10). The last one to leave writes RING_IMR
  // all-ones (render: but the parity bits) and masks the bit again. BadArgument for an engine the chip lacks (or remove without add);
  // NoWake if RING_IMR could not be reached (the count is unchanged); Dead if it read back all-ones where it may not.
  [[nodiscard]] intel_mem::MemStatus add_waiter(Engine engine);
  [[nodiscard]] intel_mem::MemStatus remove_waiter(Engine engine);
  uint32_t waiters(Engine engine) const;

  // RPS events (intel_mem::kPm* bits) to deliver: added to PMIER and unmasked in PMIMR (removed ones masked and disabled).
  void set_rps_events(uint16_t events);
  // The RPS work for the events of take_events() has run: unmask them again.
  void rps_work_done();

  // The parity procedure of section 14 (IntelGen7Parity) for the bits take_events() reported, serialized with every other GTIMR write.
  // `gt` must reach the GT with forcewake held.
  [[nodiscard]] intel_mem::MemStatus run_parity(driver::IRegisterSpace& gt, uint32_t parity_bits, L3ParityReport* report);

  // The owner of the master enable and the display sets (status file H1). The tree starts with the owner of Gen7InterruptConfig.
  // give_tree_to_display(): after DisplayLegacy's bring-up installed its interrupts (DEIER with the master, the display and PCH sets),
  // its handler is the handler: it calls gt_interrupt() at the GT step, and handle() returns false. A pass the routine left
  // unfinished is finished first. take_tree_back(): after DisplayLegacy uninstalled its interrupts (DEIER = 0), this object owns the
  // tree again: the display sets are cleared (nothing enables them here) and the master enable is set. reset() and enable() touch the
  // display sets and the master only while this object owns the tree. Dead if GTIIR reads all-ones. Threads only.
  [[nodiscard]] intel_mem::MemStatus give_tree_to_display();
  [[nodiscard]] intel_mem::MemStatus take_tree_back();
  bool own_tree() const { return __atomic_load_n(&own_tree_, __ATOMIC_ACQUIRE); }

  // The values the document gives (section 14).
  static uint32_t user_bit(Engine engine);    // in GTIIR (VEBOX: in PMIIR)
  static uint32_t error_bit(Engine engine);
  uint32_t ring_imr_value(Engine engine, bool waiting) const;
  uint32_t gt_enable_bits() const;            // GTIER
  uint32_t parity_bits() const { return parity_; }
  // What the masks hold now (for diagnostics and tests).
  uint32_t gtimr() const;
  uint32_t pmimr() const { return __atomic_load_n(&pmimr_, __ATOMIC_ACQUIRE); }

 private:
  enum class PassKind : uint8_t { None, Full, Gt };
  enum class Pass : uint8_t { Finished, Stopped, NotOurs, Dead };
  // What one handler pass has read (kept for the thread half when the routine stops).
  struct PassState {
    PassKind kind = PassKind::None;
    uint32_t resume = 0;     // index of the first register access not done yet
    uint32_t de_ier = 0, sde_ier = 0, vlv_ier = 0;
    uint32_t gt = 0, pm = 0, display = 0;
  };
  class Cursor;

  [[nodiscard]] Pass run_pass(PassKind kind, bool blocking, bool* ours);
  [[nodiscard]] Pass pass_full_ivb(Cursor& c, bool* ours);
  [[nodiscard]] Pass pass_full_byt(Cursor& c, bool* ours);
  [[nodiscard]] Pass pass_gt(Cursor& c, bool* ours);
  bool routine(PassKind kind);
  void record_gt(uint32_t gt);
  void record_pm(uint32_t pm, bool blocking);
  void publish_pmimr(bool blocking);
  void update_pmimr(uint32_t set, uint32_t clear);   // atomic change of the shadow
  void acquire_owner();
  void finish_pass_locked();   // with the handler owned
  void clear_display_sets();   // with mutex_ held
  void release_owner() { __atomic_store_n(&owner_, false, __ATOMIC_RELEASE); }
  [[nodiscard]] intel_mem::MemStatus write_ring_imr(Engine engine, bool waiting);
  void set_user_mask(Engine engine, bool masked);   // mutex_ held
  uint32_t engine_mask_bits() const;               // the user bits of the GT engines the chip has

  // Read-mostly configuration.
  IIntelGen7IrqBar& bar_;
  IIntelGen7Mmio& engines_;
  Gen7Variant variant_;
  Gen7InterruptConfig config_;
  uint32_t parity_ = 0;
  bool vebox_ = false;

  // Written by the interrupt routine (and the thread half while it owns the handler): a line of their own.
  alignas(kCacheLineBytes) bool owner_ = false;   // a handler pass is running
  bool again_ = false;                            // the routine found the handler owned: one more pass
  bool pmimr_dirty_ = false;                      // the routine could not write PMIMR from the shadow
  bool dead_ = false;
  bool own_tree_ = false;                         // this object owns the master enable and the display sets (atomic)
  uint32_t pending_gt_ = 0, pending_pm_ = 0, pending_display_ = 0;
  uint32_t deferred_ = 0;
  uint32_t rps_in_flight_ = 0;                    // RPS events masked by the routine, waiting for rps_work_done()
  uint32_t pmimr_ = 0xffffffffu;                  // the PMIMR shadow
  PassState pass_;                                // owned by whoever holds owner_

  // Thread side.
  alignas(kCacheLineBytes) mutable kernel::Mutex mutex_;
  uint32_t gtimr_ = 0xffffffffu;
  uint16_t rps_enabled_ = 0;
  uint32_t waiters_[kEngineCount] = {};
};

}  // namespace hardware::intel_gen7
