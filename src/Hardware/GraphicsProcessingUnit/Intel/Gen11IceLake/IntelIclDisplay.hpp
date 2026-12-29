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

// The Gen11 display (docs/Hardware/Intel/Gen11IceLake.md 7.1 step 14, 8 (DMC), 9.5, 12; the engine itself is the DisplaySkylakeAndLater
// unit's IntelDisplaySklDisplayDevice at display version 11). This class is the family unit's side of it (IIntelDisplaySklHost):
//
//   identification   identify() of the display unit on BAR 0 (GMD-less version 11: the fuses DFSM/DSSM), detect_pch() from the PCI
//                    ISA bridges (Ice Point, Mule Creek Canyon / Jasper Point), refused for a part that is not version 11;
//   OpRegion, VBT    ASLS (PCI config 0xFC) mapped for 8 KiB; a headless part (OpRegion 2.3+ pcon bit 13) gets no display; the VBT from
//                    the raw VBT the OpRegion names, else mailbox 4, each candidate validated (the defaults of 8.6.6 without one);
//   DMC              i915/icl_dmc_ver1_09.bin through the firmware source (8: without it the display runs without DC5/DC6);
//   scan-out         one linear XRGB8888 buffer: device memory below 2^39 (4), bound in the GGTT at a 256 KiB aligned, mappable address
//                    (DisplaySkylakeAndLater 9.1), written back from the CPU's caches once, and seen by the CPU only through the aperture
//                    (BAR 2 at the GGTT address, write-combining where the mapper can): the display does not snoop the CPU's caches;
//   FBC              stolen memory (9.5) from the first usable page to the reserved area, a first-fit allocator of offsets;
//   interrupts       the display's routine runs from the GT's thread half (IIclDisplayLink), which owns the MSI line or the polling
//                    loop; the GT bits that routine finds come back through IGtInterrupts and are serviced by the GT.
//
// Threading: start, stop, suspend and resume come from the instance's life cycle (never at the same time). display_interrupt() and
// display_service() run in the GT's thread half. Lock order: the GT's service mutex, then the display device's mutex. Because of it the
// GT link is cut by stop() before the device's shutdown() (which holds the device's mutex) and never from detach_interrupt().
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDeviceHost.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklOpRegion.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclPci.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_icl {

inline constexpr uint64_t kScanoutAlignment = 256 * 1024;      // DisplaySkylakeAndLater 9.1: versions 9 to 11
inline constexpr uint64_t kDefaultScanoutBytes = 64ull << 20;  // 5120 x 3200 x 4 bytes (the largest single mode of 12.1) fits
inline constexpr uint32_t kPciAsls = 0xFC;
inline constexpr uint64_t kOpRegionBytes = 0x2000;
inline constexpr uint32_t kMaxIsaBridges = 8;
inline constexpr uint32_t kStolenRanges = 16;

struct IclDisplayResources {
  driver::DriverServices services;        // allocator, time, pci, firmware, registers (for the aperture), register_spaces
  PciAddress function{};                  // the GPU
  driver::IRegisterSpace* mmio = nullptr; // BAR 0's registers
  IntelIclPciConfig* config = nullptr;    // the GPU's configuration space
  IntelIclGt* gt = nullptr;               // running
  uint64_t aperture_base = 0;             // BAR 2 (0: unassigned: no scan-out)
  uint16_t device_id = 0;
  uint8_t revision = 0;
};

struct IclDisplayOptions {
  bool enabled = true;
  uint64_t scanout_bytes = kDefaultScanoutBytes;   // the picture's memory (at most the aperture)
  int8_t virtual_machine = -1;                     // 1/0: the OS runs as a guest or not; -1: the CPUID hypervisor bit (1.5)
  bool s0ix = false;                               // the platform suspends to idle (the firmware's choice; DisplaySkylakeAndLater 15.3)
};

enum class IclDisplayStep : uint8_t {
  None,          // not started
  Disabled,      // options().enabled is false
  Headless,      // the OpRegion says the part has no display
  Identify,      // identify() refused the part or it is not display version 11
  OutOfMemory,
  Initialize,    // the display device found nothing to show or failed (device_error())
  Running,
};
const char* display_step_name(IclDisplayStep step);

// Where the VBT came from (8.6.1).
enum class IclVbtSource : uint8_t { None, OpRegionRaw, OpRegionMailbox4 };

// The CPUID hypervisor bit (leaf 1, ECX bit 31).
[[nodiscard]] bool cpu_reports_hypervisor();

class IntelIclDisplay final : private intel_display_skl::IIntelDisplaySklHost,
                              private intel_display_skl::IFbcStolenMemory,
                              private intel_display_skl::IGtInterrupts,
                              private IIclDisplayLink {
 public:
  IntelIclDisplay(const IclDisplayResources& resources, const IclDisplayOptions& options) : resources_(resources), options_(options) {}
  ~IntelIclDisplay() { stop(); }
  IntelIclDisplay(const IntelIclDisplay&) = delete;
  IntelIclDisplay& operator=(const IntelIclDisplay&) = delete;

  // 7.1 step 14. Running when a picture is shown; any other step leaves nothing behind (the GT keeps running without a display).
  [[nodiscard]] IclDisplayStep start();
  // Unlinks from the GT, stops the device (the picture stays, 7.3 of the display document), frees the scan-out and every buffer.
  void stop();
  // 15.3 of the display document; the GT is suspended after and resumed before. False: the display failed (suspend_status()).
  [[nodiscard]] bool suspend();
  [[nodiscard]] bool resume();

  IclDisplayStep step() const { return step_; }
  bool running() const { return step_ == IclDisplayStep::Running; }
  // The upper interfaces (null unless running).
  IGraphicsProcessingUnit* display() { return running() ? device_.get() : nullptr; }
  IPanelOutput* panel() { return running() && device_->has_panel_output() ? device_.get() : nullptr; }
  intel_display_skl::IntelDisplaySklDisplayDevice* device() { return device_.get(); }
  intel_display_skl::SklDisplayError device_error() const { return device_error_; }
  intel_display_skl::IdentifyStatus identify_status() const { return identify_status_; }
  const intel_display_skl::DisplayInfo& info() const { return info_; }
  intel_display_skl::PchType pch() const { return pch_; }
  IclVbtSource vbt_source() const { return vbt_source_; }
  bool opregion_found() const { return opregion_.has_value(); }
  bool dmc_loaded() const { return !dmc_.empty(); }
  // The scan-out buffer (0 / empty until the device asked for it).
  uint64_t scanout_ggtt() const { return scanout_ggtt_; }
  uint64_t scanout_bus() const { return scanout_.bus(); }
  uint64_t scanout_bytes() const { return scanout_.size(); }
  bool scanout_write_combined() const { return write_combined_; }
  uint32_t stolen_blocks() const { return stolen_live_; }
  uint32_t deferred_gt_interrupts() const { return __atomic_load_n(&deferred_, __ATOMIC_RELAXED); }

 private:
  // --- IIntelDisplaySklHost
  [[nodiscard]] bool scanout(intel_display_skl::IntelDisplaySklScanout* out) override;
  intel_display_skl::IFbcStolenMemory* fbc_stolen_memory() override;
  intel_display_skl::IGtInterrupts* gt_interrupts() override { return this; }
  [[nodiscard]] bool attach_interrupt(intel_display_skl::IIntelDisplaySklInterruptRoutine& routine) override;
  void detach_interrupt() override;
  void request_service() override;
  // --- IFbcStolenMemory
  uint64_t stolen_size() const override;
  [[nodiscard]] bool allocate(uint64_t bytes, uint64_t alignment, uint64_t end, uint64_t* offset) override;
  void release(uint64_t offset) override;
  // --- IGtInterrupts (called from the display's routine with the master value it read)
  void service(uint32_t master_bits) override;
  // --- IIclDisplayLink
  void display_interrupt() override;
  void display_service() override;

  [[nodiscard]] IclDisplayStep finish(IclDisplayStep step);
  [[nodiscard]] intel_display_skl::PchType find_pch() const;
  void find_opregion();
  void find_vbt();
  [[nodiscard]] bool vbt_candidate(driver::IRegisterSpace& space, uint64_t offset, uint32_t size);
  void load_dmc();
  void release_scanout();

  IclDisplayResources resources_;
  IclDisplayOptions options_;
  IclDisplayStep step_ = IclDisplayStep::None;
  intel_display_skl::DisplayInfo info_;
  intel_display_skl::PchType pch_ = intel_display_skl::PchType::None;
  intel_display_skl::IdentifyStatus identify_status_ = intel_display_skl::IdentifyStatus::Ok;
  intel_display_skl::SklDisplayError device_error_ = intel_display_skl::SklDisplayError::None;
  IntelIclPciConfig bridge_config_;
  driver::MmioRegisterSpace opregion_storage_, raw_vbt_storage_;
  Optional<intel_display_skl::IntelDisplaySklOpRegion> opregion_;
  driver::IRegisterSpace* opregion_space_ = nullptr;
  uint64_t opregion_physical_ = 0;
  Optional<ByteBuffer> vbt_, dmc_storage_;
  ConstByteView dmc_;
  IclVbtSource vbt_source_ = IclVbtSource::None;
  UniquePointer<intel_display_skl::IntelDisplaySklDisplayDevice> device_;
  // The scan-out (one buffer for the life of the display).
  driver::DmaBuffer scanout_;
  uint64_t scanout_ggtt_ = 0;
  MmioRegion aperture_;
  bool write_combined_ = false;
  // FBC's stolen memory (offsets from the start of stolen memory).
  kernel::Mutex stolen_mutex_;
  RangeAllocator<kStolenRanges> stolen_;
  uint32_t stolen_live_ = 0;
  // The interrupt routine the display attached (atomic), and whether the GT calls this object.
  intel_display_skl::IIntelDisplaySklInterruptRoutine* routine_ = nullptr;
  bool linked_ = false;
  uint32_t deferred_ = 0;
};

}  // namespace hardware::intel_icl
