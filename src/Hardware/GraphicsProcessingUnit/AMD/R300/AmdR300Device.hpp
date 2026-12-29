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

// One R300-R500 / RS4xx-RS7xx Radeon brought up and kept running (docs/Hardware/AMD/R300.md 7.1, 7.2, 7.7, 10.6, 14, 15.3): the cold
// start of 7.1 in order, the start-up sequence of 7.2 for the chip's group, shutdown and suspend (7.7), resume (the head of 7.2 then
// the sequence again), hang recovery (15.3), fences (10.6) and indirect buffers (10.5), and the interrupt line (14) with the polling
// fallback. It is built from the unit's parts (AmdR300Asic, AmdR300Bios, AmdR300MemoryController, AmdR300Gart, AmdR300Buffers,
// AmdR300Cp, AmdR300Irq, AmdR300Reset, AmdR300Surfaces) and is what AmdR300Instance offers to the registry.
//
// Every service comes in through DeviceEnvironment, so the same object runs in the kernel and against the board model of the host
// tests. start() leaves nothing behind when it fails: CP stopped, interrupts off and the line detached, GART off, every buffer and
// table given back, the PCI command register as it was.
//
// Interrupts. With an interrupt service that hands out message lines (x86-64) and a function with the MSI capability, the line is a
// message interrupt: allocate_message_line(), PciMsi programmed with the x86 message address of the destination core, attach(), and
// AmdR300Irq re-arms after each run (14). Otherwise (no service, no MSI capability, no line, attach refused: AArch64 and RISC-V for PCI
// functions) the device polls: every wait loop calls the fast routine itself and pumps the deferred work. The fast routine is
// AmdR300Irq::service(); the fence half runs in `fence_work_` (a thread, or pump() where no thread can be started).
//
// Threads. Submission (emit_fence, submit_indirect_buffer, the copies) is serialized by `ring_lock_`; wait_fence may be called from any
// number of threads; start, stop, suspend, resume and recover are the owner's (one at a time, not concurrently with submissions).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Agp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Asic.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Audio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Bios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Buffers.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Cp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Gart.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Irq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Surfaces.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_r300 {

namespace device_reg {
inline constexpr uint32_t kBusCntl = 0x0030;
inline constexpr uint32_t kHostPathCntl = 0x0130;
inline constexpr uint32_t kRbbmStatus = 0x0E40;
// PCI configuration space (PCI Local Bus specification 6.2.2).
inline constexpr uint16_t kPciCommand = 0x04;
inline constexpr uint32_t kPciMemorySpace = 1u << 1, kPciBusMaster = 1u << 2;
// The x86 interrupt message address (Intel SDM 11.11.1): 0xFEE00000 | destination APIC ID << 12.
inline constexpr uint64_t kMsiAddressBase = 0xFEE00000ull;
inline constexpr uint64_t kMsiMaxDestination = 0xFF;
}  // namespace device_reg

struct DeviceOptions {
  uint64_t gart_bytes = 512ull << 20;     // requested GART size (9.2; the chipset GART rounds it, AmdR300Memory)
  uint64_t vram_limit = 0;                // module option of 9.1 step 6 (0: none)
  uint32_t ring_bytes = 1u << 20;         // 7.2 step 10: a 1 MiB ring
  int32_t dynclks = -1;                   // the dynclks option of the PowerAgp companion (-1: the default)
  bool virtual_machine = false;           // for the posted test (RadeonKmsCore 7.3)
  bool apple_efi = false;
  bool use_interrupts = true;             // false: poll even where a line could be attached
  Optional<uint64_t> msi_destination;     // the destination core's interrupt id; default kernel::core_hardware_id(0)
  uint64_t fence_timeout_us = 10'000'000; // a fence that does not move for this long while the GPU is busy: a lock-up (15.3)
};

struct DeviceEnvironment {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* mmio = nullptr;          // BAR 2
  driver::ITimeSource* time = nullptr;
  const IPciBus* pci = nullptr;
  PciAddress function{};
  uint64_t bar0_base = 0, bar0_bytes = 0;          // the frame-buffer aperture (bus address and size)
  ByteView aperture;                               // the CPU view of BAR 0 from its start (may be shorter than the BAR, or empty)
  driver::IFirmwareSource* firmware = nullptr;     // the CP microcode (8)
  driver::IInterruptLines* interrupts = nullptr;
  amd_radeon::IAmdRadeonBiosSources* bios_sources = nullptr;
  amd_radeon::IAmdRadeonCombiosI2c* combios_i2c = nullptr;   // the I2C writes of COMBIOS scripts (may be null)
  DeviceOptions options;
};

enum class DeviceError : uint8_t {
  None,
  NoServices,      // a service the device needs is missing
  DeviceLost,      // the registers read all ones
  AgpNotDriven,    // the chip was identified with an AGP GART: there is no AGP bridge driver (status file)
  NoBios,          // no usable video BIOS on an AVIVO part (7.1 step 5), or a card that is not posted and has none
  PostFailed,      // the BIOS initialisation tables failed (7.1 step 6)
  ResetFailed,     // the engine stayed busy after the soft reset (15.3)
  Memory,          // memory sizing (9.1)
  Layout,          // no room for the GART window (9.2)
  OutOfMemory,
  Gart,            // the GART table could not be set up or enabled
  NoFirmware,      // the microcode file is not there
  BadFirmware,     // the microcode is not a whole number of entries
  RingTest,        // the CP did not run the ring test (10.4)
  IbTest,          // the CP did not run the indirect-buffer test (10.4)
  NotStarted,
};
const char* device_error_name(DeviceError error);

class AmdR300Device {
 public:
  static constexpr uint64_t kPollUs = 100;                    // the wait loops' step
  static constexpr uint64_t kIdleTimeoutUs = 2'000'000;       // suspend waits this long for the outstanding fences
  static constexpr uint64_t kRingRoomTimeoutUs = 2'000'000;   // a submission waits this long for room in the ring

  AmdR300Device(const AmdR300Chip& chip, const DeviceEnvironment& environment);
  ~AmdR300Device() { stop(); }
  AmdR300Device(const AmdR300Device&) = delete;
  AmdR300Device& operator=(const AmdR300Device&) = delete;

  // 7.1 in order (the start-up sequence of 7.2 is its last step).
  [[nodiscard]] DeviceError start();
  // Everything off and given back (7.7 shutdown, then the memory). Safe when not started.
  void stop();
  // 7.7: waits for the outstanding fences (those that do not finish are failed), keeps the BIOS scratch registers, then the shutdown.
  [[nodiscard]] bool suspend();
  // The head of 7.2 (GART disable, clock start, reset, BIOS re-post, clock start again, surface registers), the GART table restored
  // from its shadow, then the start-up sequence.
  [[nodiscard]] DeviceError resume();
  // 15.3 after a lock-up: outstanding fences failed, the soft reset (forced), and the start-up sequence again.
  [[nodiscard]] DeviceError recover();

  bool running() const { return running_; }
  DeviceError last_error() const { return error_; }
  const char* status() const;

  // 10.6: a fence after everything submitted so far. False (nothing emitted) when the CP is not running or the ring stays full.
  [[nodiscard]] bool emit_fence(uint64_t* fence);
  // 10.5 then a fence.
  [[nodiscard]] bool submit_indirect_buffer(uint64_t gpu, uint32_t dwords, uint64_t* fence);
  // Waits for `fence` (thread context), running the polling path and the deferred work meanwhile.
  [[nodiscard]] amd_radeon::FenceWait wait_fence(uint64_t fence, uint64_t timeout_us);
  uint64_t last_fence_completed() const { return fence_ring_.has_value() ? fence_ring_.value().last_complete() : 0; }
  // The polling path by itself: the fast routine where no line is attached, then the deferred work.
  void poll();

  // What start found (valid while running).
  const AmdR300Chip& chip() const { return access_.chip(); }
  const MemoryInfo& memory() const { return memory_; }
  const AddressLayout& layout() const { return layout_; }
  const BiosClocks& clocks() const { return clocks_; }
  const GpuInitResult& gpu_init() const { return gpu_init_; }
  const BiosPostReport& post_report() const { return post_; }
  bool bios_present() const { return bios_.present(); }
  bool interrupt_attached() const { return line_attached_; }
  bool msi() const { return msi_.has_value(); }
  uint32_t interrupt_line() const { return line_; }
  uint64_t hotplug_events() const { return __atomic_load_n(&hotplug_events_, __ATOMIC_ACQUIRE); }
  uint32_t host_path_cntl() const { return host_path_cntl_; }
  uint32_t fence_scratch() const { return fence_scratch_; }
  AmdR300Access& access() { return access_; }
  AmdR300Irq& irq() { return irq_; }
  AmdR300Audio& audio() { return audio_; }
  AmdR300Bios& bios() { return bios_; }
  allocators::IAllocator& allocator() { return allocator_; }
  AmdR300Cp& cp() { return cp_; }
  AmdR300Buffers& buffers() { return buffers_; }
  AmdR300Surfaces& surfaces() { return surfaces_; }
  const AmdR300Gart* gart() const { return gart_.get(); }

 private:
  class Events final : public amd_radeon::IAmdRadeonIrqEvents {
   public:
    explicit Events(AmdR300Device& owner) : owner_(owner) {}
    void hotplug(uint32_t pins) override;
    void dp_short_pulse(uint32_t) override {}   // no DisplayPort on these chips (R300.md 12)
    void audio_format(uint32_t encoders) override;   // the HDMI block of RS600/RS690/RS740 (AmdR300Audio)
    void thermal() override {}                  // no thermal interrupt on these chips (15.2)

   private:
    AmdR300Device& owner_;
  };

  [[nodiscard]] DeviceError fail(DeviceError error);
  void release();
  void enable_pci();
  void restore_pci();
  [[nodiscard]] DeviceError read_bios();
  [[nodiscard]] DeviceError setup_memory();
  [[nodiscard]] DeviceError setup_buffers();
  [[nodiscard]] DeviceError startup(bool resume);
  [[nodiscard]] DeviceError enable_gart();
  [[nodiscard]] DeviceError start_cp();
  void shutdown();
  void clear_bus_master_disable() { access_.clear_bits(device_reg::kBusCntl, access_.chip().bus_master_disable_bit()); }
  void attach_interrupt();
  void detach_interrupt();
  [[nodiscard]] bool wait_ring_room(uint32_t words);
  [[nodiscard]] bool emit_fence_locked(uint64_t* fence);
  void drain_fences(uint64_t timeout_us);
  static void on_fence_work(void* context);

  DeviceEnvironment environment_;
  allocators::IAllocator& allocator_;
  AmdR300Access access_;
  AmdR300Asic asic_;
  AmdR300Bios bios_;
  AmdR300MemoryController mc_;
  AmdR300Reset reset_;
  AmdR300Surfaces surfaces_;
  AmdR300Buffers buffers_;
  AmdR300Cp cp_;
  AmdR300Irq irq_;
  Events events_;
  amd_radeon::AmdRadeonIrq common_irq_;
  AmdR300Audio audio_;
  driver::DeferredWork fence_work_;
  Optional<AmdR300Gart> gart_;
  Optional<amd_radeon::AmdRadeonGart> gart_shadow_;
  Optional<AmdR300FenceSource> fence_source_;
  Optional<amd_radeon::AmdRadeonFenceRing> fence_ring_;
  Optional<PciMsi> msi_;
  ByteBuffer microcode_;
  GpuBuffer ring_buffer_, writeback_buffer_, ib_buffer_;
  MemoryInfo memory_;
  AddressLayout layout_;
  BiosClocks clocks_;
  BiosPostReport post_;
  GpuInitResult gpu_init_;
  kernel::Mutex ring_lock_;
  uint32_t fence_scratch_ = 0, test_scratch_ = 0, resync_scratch_ = 0;
  uint32_t host_path_cntl_ = 0;
  uint32_t saved_pci_command_ = 0;
  uint32_t line_ = 0;
  uint64_t msi_address_ = 0;
  uint16_t msi_data_ = 0;
  uint64_t hotplug_events_ = 0;   // atomic
  bool line_attached_ = false;
  bool pci_enabled_ = false;
  bool irq_installed_ = false;
  bool fence_irq_ref_ = false;   // the fence source's reference in common_irq_
  bool bus_master_done_ = false;  // the R420's once-at-load BUS_CNTL write (7.2 step 5)
  bool running_ = false;
  bool suspended_ = false;
  DeviceError error_ = DeviceError::NotStarted;
};

}  // namespace hardware::amd_r300
