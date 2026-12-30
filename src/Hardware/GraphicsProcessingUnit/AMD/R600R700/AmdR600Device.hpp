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

// One R600/R700 GPU as the driver registry binds it (docs/Hardware/AMD/R600R700.md 1.2, 1.3, 4, 7.1, 7.2, 9.1, 12, 13, 15.6; contract
// docs/Hardware/DriverArchitecture.md 3.10, 3.11, 3.14, 4.1, 4.2, 4.5).
//
// start(): the chip from the PCI device id and the bus capabilities (AGP, PCI Express), BAR 2 for the registers, the memory
// configuration, the product name: the identification and sensor probe (IGpuProbe: VRAM size, temperature), which only reads. Then,
// where the platform maps memory (DriverServices::registers), the GPU itself:
//   1. BAR 0 sized (PCI 3.0 6.2.5.1, with the function's decoding off for the moment of the probe) and its CPU-visible part mapped
//      write-combined (9.1: the length of BAR 0 capped at the VRAM size);
//   2. the display stack opened (AmdR600DisplayStack::open: the video BIOS, the ATOM interpreter, the post when the card needs one);
//   3. the function's DMA claimed (3.10), MSI programmed on x86-64 (3.11; elsewhere the device polls), and AmdR600Runtime started over
//      the same interpreter and image: the sequence driver (7.1, 7.2) with power management, UVD and HDMI audio, the decoding sessions;
//   4. the interrupt routine attached and the thread half (DeferredWork) started;
//   5. the screen lit (AmdR600DisplayStack::light) at the MC address the sequence driver placed VRAM at (9.2), or, when it does not
//      run, where the firmware's MC_VM_FB_LOCATION has it; the mode setter handed to the section 17 state (CRTC_FROM_ID).
// Each step that fails leaves the ones before it working: without the BIOS the sequence driver runs on a posted card (no DPM, no UVD
// clocks); without the sequence driver the firmware framebuffer's MC address is used and no codec is offered.
//
// Offered: probe(), display() (the screen), video_codec() while UVD runs. graphics_device() (AmdR600GraphicsDevice) while the GFX ring runs.
// suspend(): the screen off, then the runtime's suspend order (7.2); resume(): the runtime's resume (post, golden registers, start-up)
// and the screen lit again; a card whose runtime did not run is brought up from the start as at start().
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DisplayStack.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600GraphicsBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Runtime.hpp"
#if defined(__x86_64__)
#include "Hardware/Bus/Pci/PciMsi.hpp"
#endif
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_r600 {

// PCI configuration space (PCI Local Bus specification): the subsystem ids and the capability ids of section 4.
inline constexpr uint16_t kPciSubsystemOffset = 0x2C;
inline constexpr uint8_t kPciCapabilityAgp = 0x02, kPciCapabilityPciExpress = 0x10;
inline constexpr uint16_t kAmdVendorId = 0x1002;

// The probe facts of a PCI function: the device id, the subsystem ids and the AGP / PCI Express capabilities.
AmdR600ProbeFacts read_probe_facts(const IPciBus& pci, const PciDeviceInfo& device);

// The length of memory BAR `index` (PCI 3.0 6.2.5.1): memory and I/O decoding off, all-ones written, the read-back mask, the BAR and the
// command register put back. A 64-bit BAR takes the next register too. 0 for an I/O BAR or one that reads back no size.
uint64_t pci_memory_bar_bytes(const IPciBus& pci, PciAddress address, uint8_t index);
// 9.1: how many bytes of VRAM the CPU reaches through BAR 0, and the part of it the scan-out surface may use (below the sequence driver's
// reservation, 9.2).
inline uint64_t visible_vram(uint64_t bar0_bytes, uint64_t vram_bytes) { return bar0_bytes < vram_bytes ? bar0_bytes : vram_bytes; }

class AmdR600Device final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit AmdR600Device(const driver::DriverBindContext& context);
  AmdR600Device(const AmdR600Device&) = delete;
  AmdR600Device& operator=(const AmdR600Device&) = delete;

  // --- IDriverInstance and IGpuProbe
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_; }
  [[nodiscard]] bool start() override;
  void stop() override;
  // The display is switched off for the suspend and set up again (with a post if the card lost its power) on resume.
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }
  // 12, 18 step 5: the display stack (AmdR600DisplayStack) when it came up; the probe works without it.
  IGraphicsProcessingUnit* display() override { return started_ ? display_.screen() : nullptr; }
  // 13.2 "Availability": the UVD decoding sessions while UVD runs.
  IVideoCodecDevice* video_codec() override { return started_ ? runtime_.video_codec() : nullptr; }
  // 11 (F8b): the 3D device over the GFX ring while the sequence driver runs accelerated and not suspended; built at the first call,
  // kept (with every client object) across suspend and a resume that builds the sequence driver again (its GTT memory is bound into the
  // new GART), dropped by stop(). Not offered on AArch64 (the interface header has float members the kernel cannot compile there).
  graphics::IGraphicsDevice* graphics_device() override;

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return memory_.vram_bytes; }
  int32_t temperature_millicelsius() override;

  const AmdR600Chip& chip() const { return chip_; }
  const AmdR600MemoryConfig& memory() const { return memory_; }
  AmdR600Runtime& runtime() { return runtime_; }
  AmdR600DisplayStack& display_stack() { return display_; }
  AmdR600DisplayStatus display_status() const { return display_status_; }
  bool interrupt_attached() const { return line_attached_; }
  // The local APIC id the MSI message goes to, in place of core 0's (the host tests: their kernel has no core with an APIC id). Set
  // before start().
  void set_message_destination(uint64_t apic_id) { destination_ = Optional<uint64_t>(apic_id); }

  // The thread half (DeferredWork, or a caller's own loop): fences, deferred events, the UVD idle check.
  void poll();

 private:
  [[nodiscard]] bool fail(const char* status);
  [[nodiscard]] bool read_facts();
  // Steps 1 to 5 of start() (above); the reason the display did not come up goes into display_status_.
  void start_gpu();
  // Step 5: the screen over the reserved part of VRAM at the sequence driver's (or the firmware's) MC address.
  void light_display();
  void stop_gpu();
  void attach_graphics_device();
  void drop_graphics_device();
  [[nodiscard]] bool setup_interrupts();
  void stop_interrupts();
  static bool on_interrupt(void* context);
  static void on_work(void* context);
  // The mode setter that takes the hot-plug events (12.1), set while the screen is lit; cleared before the screen goes.
  void attach_hotplug();
  void detach_hotplug();

  // The deferred events of the sequence driver (RadeonKmsCore 14) for the display: hot plug and DP short pulse go to the mode setter.
  class DisplayEvents final : public amd_radeon::IAmdRadeonIrqEvents {
   public:
    void hotplug(uint32_t pins) override;
    void dp_short_pulse(uint32_t pins) override { hotplug(pins); }
    void audio_format(uint32_t) override {}   // the sequence driver gives it to the HDMI blocks itself
    void thermal() override {}
    void set(AmdR600Kms* kms);

   private:
    kernel::Mutex lock_;   // held across an event, so set(nullptr) waits for the one running
    AmdR600Kms* kms_ = nullptr;
  };

  driver::DriverBindContext context_;
  const char* status_ = "not started";
  FixedString<96> name_;
  bool started_ = false;
  AmdR600Chip chip_;
  driver::MmioRegisterSpace register_storage_;
  driver::IRegisterSpace* registers_ = nullptr;
  UniquePointer<AmdR600Mmio> mmio_;
  AmdR600MemoryConfig memory_;
  MmioRegion surface_window_;                 // BAR 0, the CPU-visible VRAM
  driver::MmioRegisterSpace vram_space_;        // the same window for the sequence driver
  uint64_t visible_bytes_ = 0;
  uint64_t firmware_mc_ = 0;                    // the MC address of VRAM offset 0 as the firmware set MC_VM_FB_LOCATION up
  AmdR600DisplayStack display_;
  AmdR600DisplayStatus display_status_ = AmdR600DisplayStatus::BadInputs;
  DisplayEvents display_events_;
  AmdR600Runtime runtime_;
#if defined(AMD_R600_GRAPHICS_DEVICE)
  // (the device before the backend: the device gives its blocks back through it)
  UniquePointer<AmdR600GraphicsBackend> graphics_backend_;
  UniquePointer<AmdR600GraphicsDevice> graphics_;
#endif
  driver::DeferredWork work_;
#if defined(__x86_64__)
  UniquePointer<PciMsi> msi_;
#endif
  Optional<driver::IInterruptLines::MessageLine> message_;
  Optional<uint64_t> destination_;
  bool line_attached_ = false;
  bool dma_claimed_ = false;
};

UniquePointer<driver::IDriverInstance> create_amd_r600(const driver::DriverBindContext& context);
// The unit's entry in the registry (Driver.unit `register:`): one PCI pattern per device id of the PciIds companion.
void register_amd_r600(driver::DriverRegistry& registry);

}  // namespace hardware::amd_r600
