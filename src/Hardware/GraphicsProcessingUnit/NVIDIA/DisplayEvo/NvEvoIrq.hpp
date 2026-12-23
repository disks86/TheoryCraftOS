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

// The display's interrupt path (docs/Hardware/Nvidia/DisplayEvo.md section 4 "Interrupt routing in PMC", 14, 14.5, and the contract's
// fast routine / DeferredWork split): a fast routine that only reads and acknowledges registers (the display status of 14.1 to 14.4, the
// GPIO edges of 12.13.1 and the AUX events of 12.11.4) and folds what it saw into atomics, and a deferred routine in a thread (or pumped
// from poll() when there is no thread) that hands the folded events to the owner's sink, where the supervisor stage work and hot-plug
// handling may sleep.
//
// Who calls the fast routine: on NV04 to TU10x without GSP-RM the family unit (or the unit itself, through fast_routine()) reads PMC
// 0x000100 and passes the status; on GA10x+ the family unit decodes interrupt-tree leaf 4 and passes the same bit masks (section 4). On a
// platform without interrupt delivery the owner calls poll() from its wait loops, which services every source without looking at PMC.
//
// Concurrency: the fast routine may run on any core, concurrently with poll() and with the owner's own register sequences. It takes no
// lock: a single atomic flag lets one caller at a time read the status registers (a second caller returns at once; a level-triggered
// line raises it again), the folded bits are atomic ORs, and channel exceptions go through a single-producer ring (the flag holder is the
// producer, the deferred routine under its mutex the consumer). The deferred routine is serialized by a kernel::Mutex, so a thread run
// and a pump() never call the sink at the same time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoAux.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInterrupt.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::nv_evo {

// The PMC interrupt bits of the display (section 4): `display` for the display engine (NV04 CRTC and PVIDEO bits, NV50+ bit 26) and
// `gpio_aux` for the GPIO and I2C/AUX block (NV50+ bit 21; none before NV50, where GPIO edges are not routed to a PMC bit by the reference).
struct NvEvoPmcBits {
  uint32_t display = 0;
  uint32_t gpio_aux = 0;
};
NvEvoPmcBits nv_evo_pmc_bits(const NvEvoChip& chip);
inline constexpr uint32_t kNvEvoPmcIntr = 0x000100;

// What the deferred routine hands to the sink: everything the fast routine saw since the last run.
struct NvEvoEvents {
  static constexpr uint32_t kMaxExceptions = 16;

  uint32_t vblank_heads = 0;
  uint8_t supervisor = 0;               // stage bits (1, 2, 4), already acknowledged; the stage work is the sink's
  bool vbios_release = false;
  bool pvideo = false;
  bool device_lost = false;             // a status register read all-ones: the GPU fell off the bus
  uint32_t error_disp = 0;
  uint32_t awaken[3] = {0, 0, 0};
  NvEvoGpioEvents gpio;
  NvEvoAuxEvents aux;
  uint32_t exception_count = 0;
  uint32_t exceptions_dropped = 0;      // the ring was full, or the fast routine's own report overflowed
  NvEvoException exceptions[kMaxExceptions];

  bool any() const {
    return vblank_heads != 0 || supervisor != 0 || vbios_release || pvideo || device_lost || error_disp != 0 || (awaken[0] | awaken[1] | awaken[2]) != 0 ||
           gpio.any() || aux.any() || exception_count != 0 || exceptions_dropped != 0;
  }
};

class INvEvoEventSink {
 public:
  // Runs in the deferred routine: a thread, or the caller of poll(). May sleep and drive the display.
  virtual void on_display_events(const NvEvoEvents& events) = 0;

 protected:
  INvEvoEventSink() = default;
  ~INvEvoEventSink() = default;
};

class NvEvoIrq {
 public:
  // `gpio` and `aux` may be null (no such block, or GSP-RM owns it). `sink` receives the events; it must outlive the object.
  NvEvoIrq(driver::IRegisterSpace& bar0, const NvEvoChip& chip, const NvEvoInterruptContext& context, NvEvoGpio* gpio, NvEvoAuxInterrupts* aux,
           INvEvoEventSink& sink);
  ~NvEvoIrq();
  NvEvoIrq(const NvEvoIrq&) = delete;
  NvEvoIrq& operator=(const NvEvoIrq&) = delete;

  // Starts the deferred work. True when it has a thread; false when it runs only from poll() (both are working states).
  bool start(const char* name);
  // Ends the deferred work. Detach the fast routine from its line first.
  void stop();

  // The fast routine for a PMC status the caller read: services the display when a `display` bit is set and the GPIO/AUX block when a
  // `gpio_aux` bit is set. True when one of them had something (the interrupt was the display's).
  bool fast(uint32_t pmc_status);
  // An InterruptRoutine (context = this) for a line the display owns alone or shares: reads PMC 0x000100 itself.
  static bool fast_routine(void* context);
  // For wait loops without interrupt delivery: services every source as if all its PMC bits were set, then runs the deferred routine.
  void poll();
  // Runs the deferred routine if it was signalled (for wait loops when there is a line but no thread).
  bool pump() { return work_.pump(); }

  // Interrupts that the fast routine found but could not report (exception ring full).
  uint32_t dropped() const { return __atomic_load_n(&dropped_, __ATOMIC_RELAXED); }

 private:
  static constexpr uint32_t kRing = 32;   // a power of two

  static void deferred_routine(void* context);
  void deferred();
  bool service_display();
  bool service_gpio_aux();
  void push_exception(const NvEvoException& e);

  driver::IRegisterSpace& bar0_;
  NvEvoChip chip_;
  NvEvoInterruptContext context_;
  NvEvoGpio* gpio_;
  NvEvoAuxInterrupts* aux_;
  INvEvoEventSink& sink_;
  NvEvoPmcBits pmc_;
  driver::DeferredWork work_;
  kernel::Mutex deferred_mutex_;

  // Written by the fast routine (atomic ORs), taken by the deferred routine (atomic exchanges).
  uint32_t in_fast_ = 0;
  uint32_t vblank_ = 0, supervisor_ = 0, flags_ = 0, error_disp_ = 0, gpio_rising_ = 0, gpio_falling_ = 0, aux_events_ = 0;
  uint32_t awaken_[3] = {0, 0, 0};
  uint32_t dropped_ = 0;
  // Single-producer ring of exceptions: head written by the fast routine holding in_fast_, tail by the deferred routine.
  uint32_t head_ = 0, tail_ = 0;
  NvEvoException ring_[kRing];
};

}  // namespace hardware::nv_evo
