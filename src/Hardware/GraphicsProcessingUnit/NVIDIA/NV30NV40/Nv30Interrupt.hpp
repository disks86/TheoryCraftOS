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

// The top level of the NV30/NV40 interrupt handler (docs/Hardware/Nvidia/NV30NV40.md sections 4 "Interrupt", 5 PMC, 7 step 16, 14):
//
//   fast routine (interrupt context): reads PMC INTR; 0 means not this device (the line may be shared), all-ones a device that fell off
//     the bus; otherwise PMC INTR_EN = 0 (the handler's "0 on entry") and the thread half is signalled. Nothing else.
//   thread half (DeferredWork, or pump() from poll() when no thread or no line exists): reads PMC INTR and hands each set bit to its
//     unit: PMPEG (bit 0), PFIFO (bit 8, with the software objects), PGRAPH (bit 12), PTIMER (bit 20), the two heads' vblank (bits 24
//     and 25: 0x600100 bit 0 written), PBUS (bit 28), the software interrupt (bit 31, cleared by writing 0); PVIDEO is acknowledged on
//     the chips that drive it (0x008100 written with its status) so a stray overlay interrupt cannot hold the line. Then INTR_EN = 1 (a
//     new edge for anything still pending), and after an MSI the chip is re-armed (section 4). The report goes to the sink.
//
// MSI is used only where Nv30Chip allows it (a known re-arm method, no BR02 bridge, little-endian host) and a message line can be had;
// the message is programmed through Nv30MessageTarget (the PCI MSI capability: the registration's, PciMsi on x86-64). Otherwise the unit
// polls: the PCI INTx pin has no line number in the driver services (contract section 3.11), so INTx is not attached.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Fifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Graph.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Mpeg.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Pbus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Pci.hpp"

namespace hardware::nv_nv30 {

// Programs the PCI MSI capability of the board with a vector (x86-64: an allocate_message_line() vector), and takes it off again.
class Nv30MessageTarget {
 public:
  [[nodiscard]] virtual bool program_message(uint32_t vector) = 0;
  virtual void clear_message() = 0;

 protected:
  ~Nv30MessageTarget() = default;
};

// What one pass of the thread half found.
struct Nv30InterruptReport {
  uint32_t pmc = 0;                 // PMC INTR as read
  bool fifo = false, graph = false, mpeg = false, timer_alarm = false, bus = false, software = false;
  bool vblank[2] = {false, false};
  uint32_t pvideo = 0;              // the PVIDEO status acknowledged
  Nv30FifoReport fifo_report{};
  Nv30GraphReport graph_report{};
  Nv30MpegReport mpeg_report{};
  Nv30PbusReport bus_report{};
  uint32_t unclaimed = 0;           // PMC bits with no unit (PMEDIA bit 4, a unit that is not set up)
  bool device_gone = false;
};
using Nv30InterruptSink = void (*)(void* context, const Nv30InterruptReport& report);

// The units the handler dispatches to. Null members are not set up: their bits are reported as unclaimed.
struct Nv30InterruptUnits {
  Nv30Fifo* fifo = nullptr;
  Nv30SoftwareObjects* software = nullptr;
  Nv30Graph* graph = nullptr;
  Nv30Mpeg* mpeg = nullptr;
  bool timer = true;                // PTIMER alarm
  bool bus = true;                  // PBUS
};

class Nv30Interrupts {
 public:
  Nv30Interrupts() = default;
  Nv30Interrupts(const Nv30Interrupts&) = delete;
  Nv30Interrupts& operator=(const Nv30Interrupts&) = delete;
  ~Nv30Interrupts() { uninstall(); }

  void configure(const Nv30Chip& chip, driver::IRegisterSpace& bar0, const Nv30InterruptUnits& units, Nv30InterruptSink sink, void* context);

  // Starts the thread half and, where allowed, a message interrupt. Always succeeds: without a line the unit polls (poll()). The PCI
  // function is needed for the NV46 re-arm through configuration space.
  void install(driver::IInterruptLines* lines, Nv30MessageTarget* target, const IPciBus* pci, PciAddress function, uint16_t pci_device,
               bool host_big_endian);
  // Detaches the line, takes the message off, stops the thread. PMC INTR_EN is left 0. Call it before the interrupt lines or the message
  // target given to install() go away (the destructor calls it too, and uses both).
  void uninstall();

  // Section 7 step 16: PMC INTR_EN = 1 (hardware sources). disable(): 0.
  void enable();
  void disable();

  bool message_signalled() const { return line_attached_; }
  bool threaded() const { return work_.threaded(); }

  // The fast routine (interrupt context).
  static bool fast_routine(void* context);
  // The thread half: one pass. False when PMC INTR was 0 (nothing to do) or the device is gone.
  bool service(Nv30InterruptReport* report);
  // From wait loops: without a line, the fast routine first; then the thread half if it was signalled. True when it ran.
  bool poll();

  // Counts, for the status text and tests.
  uint64_t serviced() const { return __atomic_load_n(&serviced_, __ATOMIC_RELAXED); }
  bool gone() const { return __atomic_load_n(&gone_, __ATOMIC_ACQUIRE); }

 private:
  static void work_routine(void* context);

  Nv30Chip chip_{};
  driver::IRegisterSpace* bar0_ = nullptr;
  Nv30InterruptUnits units_{};
  Nv30InterruptSink sink_ = nullptr;
  void* sink_context_ = nullptr;
  driver::DeferredWork work_;
  driver::IInterruptLines* lines_ = nullptr;
  Nv30MessageTarget* target_ = nullptr;
  const IPciBus* pci_ = nullptr;
  PciAddress function_{};
  uint32_t line_ = 0;
  bool line_attached_ = false;
  bool installed_ = false;
  bool gone_ = false;           // atomics: the fast routine sets it
  uint64_t serviced_ = 0;
};

}  // namespace hardware::nv_nv30
