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

// The interrupt step of the 7.1 sequence (docs/Hardware/AMD/Navi1x.md 7.1 step 4, section 14): everything a running Navi 1x needs to
// take its interrupts, over the 14.2 register sequence of AmdNavi1xIh.
//
//   - the ring's memory (14.1): 256 KiB, addressed by GPU virtual address (a GTT buffer bound in the GART) when the PSP loads the firmware
//     or the chip is an APU, by bus address (a DMA block holding the ring and the two pointer copies after it) on a discrete chip whose
//     firmware is loaded directly;
//   - the source table (14.4, AmdNavi1xIh's add_core_sources), sealed before the ring is enabled;
//   - PCI bus mastering (14.2 step 9: the command register's bit 2), given back by stop() if this class turned it on;
//   - the message interrupt (DriverArchitecture.md 3.11): a message line, programmed into the function's MSI capability and attached; when
//     the platform has none (or the function no MSI capability) the owner polls (poll() from its wait loops). RPTR_REARM follows (14.2
//     step 4: set only with MSI);
//   - the thread half (DeferredWork) that runs 14.3 through amd_core's ring; the fast routine only looks whether the write-pointer copy moved.
//   - dispatch: memory faults (9.6) are read and acknowledged through AmdNavi1xGmc::handle_fault; every other classified event goes to
//     the sink the engines lend (set_sink), and is counted.
//
// Locking: start() and stop() run in thread context from the device's bring-up, never concurrently. The fast routine reads memory and
// atomics only. The handlers run on the one thread that processes the ring (amd_core's ring lets one caller in at a time); the counters
// are atomics read by anyone; the sink pointer is published with release ordering and must outlive the interrupts (clear it first).
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xIh.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

// Where the classified events go once the engines run (fences, CP errors, SDMA traps, thermal, display, video, SMU messages).
class IAmdNavi1xInterruptSink {
 public:
  virtual void on_interrupt(const IhClassified& event, const amd_core::IvEntry& iv) = 0;

 protected:
  constexpr IAmdNavi1xInterruptSink() = default;
  ~IAmdNavi1xInterruptSink() = default;
};

inline constexpr uint64_t kMsiAddressBase = 0xFEE00000ull;   // x86 message address; destination APIC ID in bits 19:12
inline constexpr uint64_t kMsiMaxDestination = 0xFF;
inline constexpr uint16_t kPciCommandRegister = 0x04;
inline constexpr uint32_t kPciCommandBusMaster = 1u << 2;

struct InterruptsSetup {
  AmdNavi1xGc* gc = nullptr;
  amd_core::AmdCoreMmio* mmio = nullptr;
  amd_core::AmdCoreWriteback* writeback = nullptr;   // the write-pointer and read-pointer slots of a GPU-VA ring
  IAmdNavi1xGpuMemory* memory = nullptr;             // the GTT ring
  allocators::IAllocator* allocator = nullptr;       // the bus-address ring
  driver::IRegisterSpace* doorbells = nullptr;       // null: the read pointer goes to IH_RB_RPTR (14.3 step 3)
  AmdNavi1xGmc* gmc = nullptr;                       // memory faults (9.6); null: they are only counted
  const IPciBus* pci = nullptr;
  PciAddress function{};
  driver::IInterruptLines* lines = nullptr;          // null: polled
  Optional<uint64_t> msi_destination;                // the core's interrupt-message id; empty: core 0's (kernel::core_hardware_id)
  uint64_t dummy_page_bus = 0;                       // 14.2 step 2
  bool apu = false;
  bool psp_loads_firmware = true;
  uint32_t sdma_instances = 2;
  bool power_sources = false;   // 15.6: also the THM, ROM_SMUIO CTF and MP1 sources (add_power_sources)
  ArrayView<const uint8_t> display_sources;   // 12: the display's sources on IH client DCE 0x04 (display_irq_sources)
};

enum class InterruptsStatus : uint8_t {
  kOk,
  kBadSetup,     // a required pointer is missing or the SDMA count is not 1 or 2
  kNoMemory,     // the ring could not be allocated
  kSources,      // the source table did not take every source
  kBadRing,      // amd_core refused the ring, or AmdNavi1xIh did (14.2 preconditions)
  kProtectedWrite,
  kBusMaster,
  kDeviceLost,
};
const char* interrupts_status_name(InterruptsStatus status);

class AmdNavi1xInterrupts final : private IAmdNavi1xBusMaster {
 public:
  AmdNavi1xInterrupts() = default;
  ~AmdNavi1xInterrupts() { stop(); }
  AmdNavi1xInterrupts(const AmdNavi1xInterrupts&) = delete;
  AmdNavi1xInterrupts& operator=(const AmdNavi1xInterrupts&) = delete;

  // 7.1 step 4 "interrupt handler": allocates the ring, fills and seals the source table, attaches the message line (if any), runs 14.2
  // and starts the thread half. On failure everything is given back and the IH left disabled.
  [[nodiscard]] InterruptsStatus start(const InterruptsSetup& setup);
  // The ring disabled (14.2 "Disabling"), the line detached, MSI off, the thread ended, bus mastering given back if start() took it, the
  // memory released. Safe when not started.
  void stop();
  bool running() const { return ih_.has_value() && ih_.value().enabled(); }

  // Without a line: looks at the ring and runs the thread half in the caller. With one: runs a pending thread half in the caller (for
  // wait loops before the scheduler runs). Returns the entries the call handled.
  uint32_t poll();
  bool message_interrupts() const { return attached_; }
  bool bus_address() const { return bus_address_; }
  AmdNavi1xIh* ih() { return ih_.has_value() ? &ih_.value() : nullptr; }
  const amd_core::AmdCoreIrqTable& table() const { return table_; }

  void set_sink(IAmdNavi1xInterruptSink* sink) { __atomic_store_n(&sink_, sink, __ATOMIC_RELEASE); }
  // How many entries of each event were dispatched since start().
  uint64_t count(IhEvent event) const;
  // The last memory fault read through the GMC (valid when count(kVmFault) != 0 and a GMC was given).
  VmFault last_fault() const;

  static constexpr uint32_t kEvents = static_cast<uint32_t>(IhEvent::kMailboxAcknowledged) + 1;

 private:
  bool enable_bus_mastering() override;
  static bool on_message(void* context);
  static void on_work(void* context);
  static void on_entry(void* context, const amd_core::IvEntry& iv);
  void attach_message_line(const InterruptsSetup& setup);
  void detach_message_line();
  [[nodiscard]] InterruptsStatus fail(InterruptsStatus status);

  // Fields read by the fast routine and the counters first; the setup-time state after.
  uint64_t counts_[kEvents] = {};
  IAmdNavi1xInterruptSink* sink_ = nullptr;
  Optional<amd_core::AmdCoreIhRing> ring_;
  Optional<AmdNavi1xIh> ih_;
  amd_core::AmdCoreIrqTable table_;
  driver::DeferredWork work_;
  Optional<PciMsi> msi_;
  driver::DmaBuffer bus_ring_;
  amd_fw::GpuBuffer gtt_ring_;
  IAmdNavi1xGpuMemory* memory_ = nullptr;
  AmdNavi1xGmc* gmc_ = nullptr;
  const IPciBus* pci_ = nullptr;
  PciAddress function_{};
  driver::IInterruptLines* lines_ = nullptr;
  uint32_t line_ = 0;
  bool attached_ = false;
  bool bus_master_taken_ = false;
  bool bus_address_ = false;
  bool work_started_ = false;
  VmFault last_fault_;          // under fault_lock_ (a kernel::Mutex: the handlers run in a thread, never in the fast routine)
  mutable kernel::Mutex fault_lock_;
};

}  // namespace hardware::amd_navi1x
