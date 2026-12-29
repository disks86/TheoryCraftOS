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

// One Fermi GPU brought up in the order of docs/Hardware/Nvidia/NVC0Fermi.md 7.1:
//
//   1. the chip from BOOT0 and the byte order (BOOT1);
//   2. DEVINIT through the VBIOS init scripts when the board was not POSTed, or always after a suspend (NvFermiVbios, nvf_devinit);
//   3. every engine out of reset, both interrupt trees disarmed (14.1);
//   4. PBUS, PRIVRING, PTIMER, the PCIe set-up and the engine fuses;
//   5. the memory size and layout, the LTC layout (9.6, 9.7);
//   6. with the apertures (BAR1 and the instance BAR mapped): the MMU control, the BAR2 and BAR1 spaces, instance memory, the comptag RAM
//      and the flush page (NvFermiMemory);
//   7. the temperature sensor and the clocks the VBIOS set (15.2, 15.6);
//   8. PFIFO (10.2, NvFermiFifo), then the PMC trees armed for the units the device services, the interrupt line attached (or polling).
//
// That is the "driving" tier: channels, submissions and fences work. PGRAPH (firmware, golden context), the copy and video engines, the
// PMU and the display are not composed yet (status file C9); a channel can carry host methods (semaphores, the software object) only.
// Without apertures the device stops after step 5 and 7 (the "probe" tier: identified and watched, not driven).
//
// start() fails without leaving anything behind: PFIFO and the memory are stopped, the interrupt line detached, the engine enables of
// 0x000200 restored and both interrupt trees disarmed.
//
// Interrupts (14.1, DriverArchitecture.md 3.11). The fast routine (`on_interrupt`) only reads 0x000100/0x000104, and when a unit is
// pending disarms the two trees and signals the deferred work; it takes no lock. The deferred work runs the PMC routine of 14.1 under the
// device lock and dispatches PFIFO (14.3, with the recovery of 10.11), PBUS, PRIVRING, PTIMER, GPIO/AUX and LTC; the trees are re-armed
// at its end (with the MSI re-arm of 4.2). Without a line or a thread, poll() and the waits run both halves themselves.
//
// Lock order: the device lock (`lock_`) is the only lock of the unit; NvFermiMemory and NvFermiFifo are reached only under it. Calls from
// several threads are safe; start(), stop() and resume() must not race with each other (the owning instance serializes them).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiClock.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMaster.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiPmcInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiTherm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiUnitInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVbios.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_fermi {

// BAR1 address of the USERD array (128 x 4 KiB, 10.4): the first MiB of BAR1 stays unused, the array takes the second.
inline constexpr uint64_t kNvfUserdBar1 = 0x100000;
// The part of BAR1 the CPU needs mapped: up to the end of the USERD array.
inline constexpr uint64_t kNvfBar1Window = kNvfUserdBar1 + uint64_t{kNvfChannels} * kNvfUserdBytes;

struct NvFermiDeviceConfig {
  bool big_endian_host = false;
  bool pcie = true;            // the function has a PCI Express capability (extended tags, 4.2)
  bool force_post = false;     // run the init scripts even when the board looks POSTed (after a suspend: VideoBios section 7)
  NvFermiVbiosSources vbios;   // where the image may come from besides BAR0 (PRAMIN, PROM)
  // The driving tier. Both apertures, or the device stays at the probe tier.
  NvFermiBarLayout bars;                  // nvf_size_bars
  driver::IRegisterSpace* bar1 = nullptr; // BAR1 from offset 0, at least kNvfBar1Window bytes
  ByteView instance_view;                 // the instance BAR from offset 0 (the CPU's view of instance memory)
  uint64_t instance_bytes = 0;            // 0: NvFermiMemory's default
  // Interrupt delivery: a line to attach to (`interrupts` null: poll), and whether it is MSI (4.2 re-arm).
  driver::IInterruptLines* interrupts = nullptr;
  uint32_t line = 0;
  bool line_level = true;
  bool msi = false;
};

// Where start() stopped.
enum class NvFermiStartStep : uint8_t {
  None, Identify, ByteOrder, Post, Pmc, Ptimer, Fuses, Memory, Thermal, Clocks, MemorySpaces, Pfifo, Interrupts, Done,
};
const char* nvf_start_step_name(NvFermiStartStep step);

enum class NvFermiTier : uint8_t { Off, Probe, Driving };

// What the deferred work has handled since start().
struct NvFermiInterruptStats {
  uint32_t fast_claimed = 0;       // fast-routine calls that found a pending unit
  uint32_t fast_ignored = 0;       // calls that found nothing armed pending (a shared line, a spurious one)
  uint32_t runs = 0;               // deferred-work passes
  uint32_t pfifo = 0, pbus = 0, privring = 0, ptimer = 0, gpio = 0, ltc = 0;
  uint32_t masked_units = 0;       // PMC bits taken out of 0x000640 (pending without a handler)
  uint32_t recoveries = 0;         // 10.11 passes
  uint32_t channels_killed = 0;
  bool device_lost = false;
  NvFermiFifoReport last_fifo;     // the last PFIFO pass
  NvFermiPbusReport last_pbus;
};

class NvFermiDevice final : private INvFermiEngineRecovery, private INvFermiUnitInterruptHandler {
 public:
  NvFermiDevice(allocators::IAllocator& allocator, driver::IRegisterSpace& bar0, driver::ITimeSource& time)
      : allocator_(allocator), bar0_(bar0), time_(time), vbios_(allocator) {}
  ~NvFermiDevice() { stop(); }
  NvFermiDevice(const NvFermiDevice&) = delete;
  NvFermiDevice& operator=(const NvFermiDevice&) = delete;

  // The sequence of the file comment. NotFermi, NoDevice, Timeout, DeviceError, NoSpace as the steps report them; NoFirmware for a board
  // that needs DEVINIT and has no readable VBIOS image or init table; DeviceError for a boot script that failed. `failed_step()` says
  // where, `status()` in words.
  [[nodiscard]] NvFermiStatus start(const NvFermiDeviceConfig& config);
  // Detaches the line, stops PFIFO (every channel killed, its fences failed) and the memory, disarms both interrupt trees. The engines
  // stay enabled (another driver, or the next start, expects the GPU as the VBIOS left it).
  void stop();

  bool running() const { return tier_ != NvFermiTier::Off; }
  NvFermiTier tier() const { return tier_; }
  NvFermiStartStep failed_step() const { return failed_; }
  const char* status() const { return status_; }
  const NvFermiDevinitReport& devinit_report() const { return devinit_; }
  bool posted_by_driver() const { return devinit_.step == NvFermiDevinitStep::Done; }

  const NvFermiChip& chip() const { return chip_; }
  uint32_t crystal_khz() const { return crystal_khz_; }
  const NvFermiFb& fb() const { return fb_; }
  const NvFermiEngineFuses& fuses() const { return fuses_; }
  const NvFermiClocks& clocks() const { return clocks_; }
  uint8_t copy_engines() const { return copy_engines_; }
  bool sensor() const { return therm_.calibrated; }
  // The temperature in degrees C. Unsupported without the calibrated sensor (15.6), NoDevice for a GPU that fell off the bus.
  [[nodiscard]] NvFermiStatus temperature(uint32_t* celsius);

  // ---- The driving tier (thread-safe). BadArgument when the device is not driving. ----

  // A channel (10.3) on the runlist; see NvFermiFifo::create_channel.
  [[nodiscard]] NvFermiStatus create_channel(const NvFermiChannelConfig& config, uint32_t* id);
  [[nodiscard]] NvFermiStatus destroy_channel(uint32_t id);
  // One submission and its fence; see NvFermiFifo::submit.
  [[nodiscard]] NvFermiStatus submit(uint32_t id, const NvFermiSubmission& submission, uint64_t* fence);
  [[nodiscard]] NvFermiStatus wait_on(uint32_t id, uint32_t other, uint64_t fence);
  // Waits up to `timeout_us` for a fence of channel `id`: reads the semaphore slots, runs the interrupt halves while waiting (polling
  // when no line is attached) and never holds the device lock while it sleeps. Failed for a channel that was killed or destroyed.
  [[nodiscard]] driver::FenceStatus wait_fence(uint32_t id, uint64_t fence, uint64_t timeout_us);
  // Maps a buffer into a channel's address space (9.2, 9.3) at a free range; see NvFermiMemory::map.
  [[nodiscard]] NvFermiStatus map_channel(uint32_t id, const NvFermiMapping& mapping, NvFermiMapped* out, uint64_t* va);
  [[nodiscard]] NvFermiStatus unmap_channel(uint32_t id, uint64_t va, uint64_t bytes, const NvFermiMapped& mapped);
  // VRAM for the caller's buffers (9.6); see NvFermiMemory::allocate_vram.
  [[nodiscard]] Optional<nv_memfifo::NvMemFifoVramBlock> allocate_vram(const nv_memfifo::NvMemFifoVramRequest& request);
  [[nodiscard]] bool release_vram(uint64_t address);

  // ---- Interrupts ----

  // The fast routine of the line (static, for IInterruptLines::attach). Lock-free.
  static bool on_interrupt(void* context);
  // Without a line: the fast routine, then the deferred work in the caller. With one: only the deferred work if it is pending.
  void poll();
  bool line_attached() const { return line_attached_; }
  bool work_threaded() const { return work_.threaded(); }
  uint32_t armed_units() const { return __atomic_load_n(&armed_, __ATOMIC_RELAXED); }
  NvFermiInterruptStats interrupt_stats();

  // For the tests' GPU model, which runs inside a register hook while the device holds its lock: the PFIFO object. Null below the
  // driving tier. Never call it from outside such a hook.
  NvFermiFifo* fifo_under_lock() { return fifo_.get(); }
  NvFermiMemory* memory_under_lock() { return memory_.get(); }

 private:
  [[nodiscard]] NvFermiStatus fail(NvFermiStartStep step, NvFermiStatus status, const char* text);
  [[nodiscard]] NvFermiStatus master_setup();
  [[nodiscard]] NvFermiStatus post(const NvFermiDeviceConfig& config);
  [[nodiscard]] NvFermiStatus start_driving(const NvFermiDeviceConfig& config);
  void stop_driving();
  [[nodiscard]] bool claim();             // the fast routine's work
  static void on_work(void* context);
  void service();                         // the deferred work (under the lock)
  void pump_interrupts();
  bool driving() const { return tier_ == NvFermiTier::Driving; }   // under lock_ (or in the thread that runs start/stop)
  void set_tier(NvFermiTier tier);

  // INvFermiEngineRecovery: no engine but PFIFO is brought up yet, so an engine pulsed by 10.11 cannot be made usable again.
  bool reinit_engine(NvFermiEngine engine) override;
  // INvFermiUnitInterruptHandler: one PMC unit of the deferred work.
  void on_unit_interrupt(uint32_t bit) override;

  allocators::IAllocator& allocator_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  kernel::Mutex lock_;
  NvFermiVbios vbios_;
  NvFermiDevinitReport devinit_;
  NvFermiChip chip_;
  uint32_t crystal_khz_ = 0;
  NvFermiFb fb_;
  NvFermiLtcLayout ltc_;
  NvFermiEngineFuses fuses_;
  NvFermiClocks clocks_;
  NvFermiThermState therm_;
  uint8_t copy_engines_ = 0;
  uint32_t saved_enables_ = 0;
  NvFermiTier tier_ = NvFermiTier::Off;
  NvFermiStartStep failed_ = NvFermiStartStep::None;
  const char* status_ = "not started";

  UniquePointer<NvFermiMemory> memory_;
  UniquePointer<NvFermiFifo> fifo_;

  driver::DeferredWork work_;
  driver::IInterruptLines* lines_ = nullptr;
  uint32_t line_ = 0;
  bool line_attached_ = false;
  bool msi_ = false;
  uint32_t armed_ = 0;                    // the PMC stall enables (0x000640) the device armed; atomic: the fast routine reads it
  NvFermiInterruptStats stats_;           // under lock_
  uint32_t fast_claimed_ = 0, fast_ignored_ = 0;   // atomics: the fast routine counts here
};

}  // namespace hardware::nv_fermi
