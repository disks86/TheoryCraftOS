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

// The GT interrupts of a Gen9 device (docs/Hardware/Intel/Gen9Skylake.md 14) over the memory-and-submission unit's IntelMemInterrupts
// (the Gen8 tree: master 0x44200, the four GT banks, RING_IMR):
//
//   install()    setup steps 1 to 3 and 5 (IntelMemInterrupts::reset() then enable() in execlist mode: every bank masked and cleared
//                twice, banks 0, 1 and 3 with user, error, context switch and semaphore wait of each engine the GT has, bank 2 off until
//                RPS enables it, RING_IMR = ~0x0108, master enable last); then one message line (MSI): allocated, programmed into the
//                function through IIntelSklMessageTarget, attached as an edge. Without lines, a target, a free line or when attach()
//                refuses, the unit polls (poll() from its wait loops): that is not a failure.
//   on_interrupt()  the fast routine, handler steps 1 and 2: the master read with the master disabled (IntelMemInterrupts::fast_check);
//                no GT group pending: not ours (the master is enabled again at once). Pending: the master value is kept for the thread
//                half (atomics only) and the deferred work signalled; the master stays disabled until the thread half has cleared the
//                banks (nothing is lost: IIR is sticky).
//   thread half  handler steps 3, 5 and 6: each pending bank's IIR read and written back, master enabled again, then the remembered bits
//                handed to the listener: per engine its events; an error event with the engine's EIR read and cleared (bit 0, the
//                instruction error, means a hang of the running context: the listener resets the engine); the PM events (RPS).
//   uninstall()  everything masked and the master off (IntelMemInterrupts::reset()), the line detached, MSI off, the thread stopped.
//   set_guc_events()  bank 2 bits 31:16, the GuC's vector (14; GuCHuC.md 5.1: GUC2HOST is bit 31), while the GuC runs (I7). Bank 2 then
//                belongs to this class: the shared code's PM events are set to none (so its handler leaves the bank alone), and this class
//                writes the bank's IER and IMR with the RPS events in bits 15:0 and the GuC's in bits 31:16, reads and clears its IIR once
//                in the thread half and hands the two halves to the listener. Without GuC events bank 2 is the shared code's as before.
//
// Display and PCH groups (handler step 4) are the display unit's. Without a display link this class only looks at master bits 6:0. With
// one (set_display(), status file K1; section 12: "the master interrupt register is shared"):
//   - the fast routine also takes the interrupt when a display group bit (16-18, 20, 22, 23) is set, and keeps the master disabled;
//   - the thread half services the GT banks (step 3), then runs the display unit's own routine for the master (step 4: it reads the
//     master again, services its groups and enables the master at its end, step 5; the GT bits it finds come back through defer()), then,
//     after the listener, the display's thread half (also when the display asked for it with request_display_service()).
// The link survives uninstall() and install() (suspend, resume, a GT reset); only set_display(nullptr) cuts it.
//
// Threading: install/uninstall from the device instance's thread; on_interrupt from interrupt context on any core (no lock); the thread
// half runs in DeferredWork's thread (or in poll() without one) and calls the listener with no lock of this class held. The display link
// is called under link_mutex_, which set_display() takes: after set_display(nullptr) returns, no call into the old link is running.
// Lock order: link_mutex_, then whatever the link takes (the display device's lock). set_display() may be called with the display
// device's lock held only while no link is set (nothing then calls into the device under link_mutex_).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_skl {

namespace irq {
inline constexpr uint32_t kMaster = 0x44200;
inline constexpr uint32_t kMasterEnable = 1u << 31;
inline constexpr uint32_t kMasterGtGroups = 0x7Fu;     // bits 6:0: render, blitter, VCS0, VCS1, PM, GuC, VECS
inline constexpr uint32_t kMasterPm = 1u << 4;
inline constexpr uint32_t kMasterGuc = 1u << 5;
inline constexpr uint32_t kMasterDisplayGroups = 0x00D70000u;   // bits 16-18 pipes A-C, 20 port, 22 misc, 23 PCH (14)
inline constexpr uint32_t kGucShift = 16;           // bank 2: the GuC's vector in bits 31:16
constexpr uint32_t bank_isr(uint32_t n) { return 0x44300 + 0x10 * n; }
constexpr uint32_t bank_imr(uint32_t n) { return 0x44304 + 0x10 * n; }
constexpr uint32_t bank_iir(uint32_t n) { return 0x44308 + 0x10 * n; }
constexpr uint32_t bank_ier(uint32_t n) { return 0x4430C + 0x10 * n; }
inline constexpr uint32_t kEngineEvents = 0x0909u;     // user interrupt, error, context switch, semaphore wait (setup step 2)
inline constexpr uint32_t kRingImr = 0xA8;             // per engine (5.1)
inline constexpr uint32_t kRingImrDelivered = ~0x0108u;   // setup step 3: context switch and error always delivered
inline constexpr uint32_t kEir = 0xB0;
inline constexpr uint32_t kEirInstructionError = 1u << 0;
}  // namespace irq

// The PCI function's MSI capability (PciMsi in the device instance, a recorder in tests).
class IIntelSklMessageTarget {
 public:
  // Programs the message for `vector` and enables MSI. False: the function has no usable MSI capability.
  [[nodiscard]] virtual bool program_message(uint32_t vector) = 0;
  virtual void clear_message() = 0;

 protected:
  constexpr IIntelSklMessageTarget() = default;
  ~IIntelSklMessageTarget() = default;
};

// What the thread half hands on (handler step 6). Called with no lock of IntelSklInterrupts held.
class IIntelSklInterruptListener {
 public:
  // The events of one engine (intel_mem::kEvent* bits: user interrupt, error, context switch, semaphore wait).
  virtual void on_engine_events(Engine engine, uint16_t events) = 0;
  // An error event: the engine's EIR as it was read (and then cleared). `hang`: bit 0, the instruction error.
  virtual void on_engine_error(Engine engine, uint32_t eir, bool hang) = 0;
  // RPS events of the PM bank (intel_mem::kPm* bits).
  virtual void on_pm_events(uint16_t events) = 0;
  // The GuC's vector bits of bank 2 (only while set_guc_events() enabled some).
  virtual void on_guc_events(uint16_t vector) { (void)vector; }

 protected:
  constexpr IIntelSklInterruptListener() = default;
  ~IIntelSklInterruptListener() = default;
};

// The display unit's side of the shared master register (12, 14 handler step 4), called from the thread half under the link mutex.
class IIntelSklDisplayLink {
 public:
  // The display's routine for the master register. True: it ran and enabled the master again at its end; false: nothing ran (the
  // caller enables the master).
  [[nodiscard]] virtual bool display_interrupt() = 0;
  // The display's thread half.
  virtual void display_service() = 0;

 protected:
  constexpr IIntelSklDisplayLink() = default;
  ~IIntelSklDisplayLink() = default;
};

// The engines of an EngineMask in the memory-and-submission unit's form.
intel_mem::EngineSet engine_set_of(EngineMask engines);
// The Engine of an (engine class, instance) on Gen9; false for one the family does not have.
[[nodiscard]] bool engine_of(intel_mem::EngineClass engine_class, uint32_t instance, Engine* out);

class IntelSklInterrupts {
 public:
  IntelSklInterrupts(intel_mem::IntelMemUncore& uncore, EngineMask engines);
  ~IntelSklInterrupts() { uninstall(); }
  IntelSklInterrupts(const IntelSklInterrupts&) = delete;
  IntelSklInterrupts& operator=(const IntelSklInterrupts&) = delete;

  // Dead / NoWake when the GT does not answer (nothing is enabled then); BadArgument without a listener or with an engine mask that
  // has no render engine. Busy when installed. Ok also when the unit polls (delivered() false).
  [[nodiscard]] intel_mem::MemStatus install(driver::IInterruptLines* lines, IIntelSklMessageTarget* target,
                                             IIntelSklInterruptListener* listener);
  // Safe to call twice and without install().
  void uninstall();

  bool installed() const { return __atomic_load_n(&installed_, __ATOMIC_ACQUIRE); }
  bool delivered() const { return __atomic_load_n(&delivered_, __ATOMIC_ACQUIRE); }
  bool threaded() const { return work_.threaded(); }
  uint32_t line() const { return line_; }
  // The device stopped answering (a master read all-ones in the thread half or in poll()).
  bool dead() const { return __atomic_load_n(&dead_, __ATOMIC_ACQUIRE); }
  uint64_t interrupts() const { return __atomic_load_n(&interrupts_, __ATOMIC_RELAXED); }
  uint64_t not_ours() const { return __atomic_load_n(&not_ours_, __ATOMIC_RELAXED); }

  // InterruptRoutine: `context` is the IntelSklInterrupts.
  static bool fast_routine(void* context) { return static_cast<IntelSklInterrupts*>(context)->on_interrupt(); }
  bool on_interrupt();
  // For wait loops: the fast routine by hand when no line is attached, then the thread half when no thread runs it.
  void poll();

  // A request waiter on an engine: its user interrupt is unmasked in RING_IMR while the count is above 0 (setup step 3).
  [[nodiscard]] intel_mem::MemStatus add_waiter(Engine engine);
  [[nodiscard]] intel_mem::MemStatus remove_waiter(Engine engine);
  // RPS (15.3 step 5): the PM bank's events.
  [[nodiscard]] intel_mem::MemStatus set_pm_events(uint16_t events);
  // The GuC's vector bits to deliver from bank 2 bits 31:16 (0: none, bank 2 handed back to the shared code). Cleared by uninstall().
  // NotReady when not installed.
  [[nodiscard]] intel_mem::MemStatus set_guc_events(uint16_t vector);
  uint16_t guc_events() const { return __atomic_load_n(&guc_events_, __ATOMIC_ACQUIRE); }

  // The display unit's link (null: none). Waits for a thread half that is calling the old link. Kept across uninstall()/install().
  void set_display(IIntelSklDisplayLink* link);
  bool display_linked() const { return __atomic_load_n(&display_, __ATOMIC_ACQUIRE) != nullptr; }
  // The GT bits of a master value the display's routine read (it owns the master while it runs): serviced by the next thread half.
  void defer(uint32_t master);
  // The display asked for its thread half.
  void request_display_service();
  uint64_t display_interrupts() const { return __atomic_load_n(&display_interrupts_, __ATOMIC_RELAXED); }
  uint64_t display_services() const { return __atomic_load_n(&display_services_, __ATOMIC_RELAXED); }
  uint64_t deferred() const { return __atomic_load_n(&deferred_, __ATOMIC_RELAXED); }

  intel_mem::IntelMemInterrupts& core() { return core_; }

 private:
  static intel_mem::InterruptConfig config_of(EngineMask engines);
  static void thread_half(void* context);
  void run_thread_half();
  void stop_delivery();
  void write_bank2_locked();
  // Bank 2 read and cleared once (GuC mode). False: the device read all-ones.
  [[nodiscard]] bool service_bank2(uint16_t* pm, uint16_t* guc);

  intel_mem::IntelMemUncore& uncore_;
  EngineMask engines_;
  intel_mem::IntelMemInterrupts core_;
  driver::DeferredWork work_;
  driver::IInterruptLines* lines_ = nullptr;
  IIntelSklMessageTarget* target_ = nullptr;
  IIntelSklInterruptListener* listener_ = nullptr;
  uint32_t line_ = 0;
  bool installed_ = false;     // atomic (read by the fast routine)
  bool delivered_ = false;     // atomic
  bool dead_ = false;          // atomic
  uint32_t pending_master_ = 0;   // atomic: master values the fast routine saw, for the thread half
  kernel::Mutex bank2_mutex_;     // set_pm_events / set_guc_events (the thread half reads guc_events_ without it)
  uint16_t pm_events_ = 0;        // under bank2_mutex_: what RPS asked for
  uint16_t guc_events_ = 0;       // atomic, written under bank2_mutex_
  uint64_t interrupts_ = 0;    // atomic
  uint64_t not_ours_ = 0;      // atomic
  kernel::Mutex link_mutex_;                    // set_display and the thread half's calls into the link
  IIntelSklDisplayLink* display_ = nullptr;     // atomic (read by the fast routine), written under link_mutex_
  bool display_requested_ = false;              // atomic
  uint64_t display_interrupts_ = 0;             // atomic
  uint64_t display_services_ = 0;               // atomic
  uint64_t deferred_ = 0;                       // atomic
};

}  // namespace hardware::intel_skl
