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

// The display of a Gen9 GPU (docs/Hardware/Intel/Gen9Skylake.md 12; the engine itself is the DisplaySkylakeAndLater unit's
// IntelDisplaySklDisplayDevice at display version 9, or 10 on Gemini Lake). This class is the GT side of it (IIntelDisplaySklHost):
//
//   identification   identify() of the display unit on BAR 0 (version 9 or 10 with the DFSM fuses), refused when the version is not the
//                    one the GT's platform has; detect_pch() from the PCI ISA bridges (Sunrise Point, Union Point, Cannon Point, Comet
//                    Point; none on Broxton and Gemini Lake);
//   OpRegion, VBT    ASLS (PCI configuration 0xFC) mapped for 8 KiB; a headless part (OpRegion pcon bit 13) gets no display; the VBT from
//                    the raw VBT the OpRegion names, else mailbox 4, each candidate validated (the display unit's defaults without one);
//   DMC              the file the display unit names for the platform, through the firmware source (without it: no DC5/DC6);
//   scan-out         one linear XRGB8888 buffer: DMA memory below 2^39 (4), bound uncached (9.3: scan-out is uncached from the GPU's point
//                    of view) in the GGTT at a 256 KiB aligned, mappable address (DisplaySkylakeAndLater 9.1), written back from the CPU's
//                    caches once, and seen by the CPU only through the aperture (BAR 2 at the GGTT address, write-combining where the
//                    mapper can): the display does not snoop the CPU's caches. Linear needs no resolve (12: only a CCS surface would);
//   FBC              stolen memory (4) from the first usable page to the firmware's reserved area, a first-fit allocator of offsets;
//   interrupts       the master register is shared (12, 14): the display's routine runs from the GT's interrupt thread half
//                    (IIntelSklDisplayLink), which owns the MSI line or the polling loop; the GT bits that routine finds come back
//                    through IGtInterrupts and are serviced by the GT's next thread half.
//
// 12: "A GT reset does not disturb the display on Gen9": the link and the device are kept across IntelSklGt::reset_gt().
//
// Threading: start, stop, suspend and resume come from the instance's life cycle (never at the same time). display_interrupt() and
// display_service() run in the GT's thread half under its link mutex. Lock order: the link mutex, then the display device's mutex. So the
// link is cut by stop() before the device's shutdown() (which holds the device's mutex), and never from detach_interrupt().
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDeviceHost.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklOpRegion.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPci.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_skl {

inline constexpr uint64_t kScanoutAlignment = 256 * 1024;      // DisplaySkylakeAndLater 9.1: versions 9 to 11
inline constexpr uint64_t kDefaultScanoutBytes = 32ull << 20;  // 4096 x 2160 x 4 bytes (the largest single-pipe mode of version 9) fits
inline constexpr uint32_t kPciAsls = 0xFC;
inline constexpr uint64_t kOpRegionBytes = 0x2000;
inline constexpr uint32_t kMaxIsaBridges = 8;
inline constexpr uint32_t kStolenRanges = 16;

struct SklDisplayResources {
  driver::DriverServices services;        // allocator, time, pci, firmware, registers (for the aperture), register_spaces
  PciAddress function{};                  // the GPU
  driver::IRegisterSpace* mmio = nullptr; // BAR 0's registers
  driver::IRegisterSpace* config = nullptr;   // the GPU's configuration space
  IntelSklGt* gt = nullptr;               // running
  uint64_t aperture_base = 0;             // BAR 2 (0: unassigned: no scan-out)
};

struct SklDisplayOptions {
  bool enabled = true;
  uint64_t scanout_bytes = kDefaultScanoutBytes;   // the picture's memory (at most the aperture)
  int8_t virtual_machine = -1;                     // 1/0: the OS runs as a guest or not; -1: the CPUID hypervisor bit
  bool s0ix = false;                               // the platform suspends to idle (the firmware's choice; DisplaySkylakeAndLater 15.3)
};

enum class SklDisplayStep : uint8_t {
  None,          // not started
  Disabled,      // options().enabled is false
  Guest,         // a GVT-g vGPU (15.8): the host owns the display engine
  Headless,      // the OpRegion says the part has no display
  Identify,      // identify() refused the part, or its display version is not the platform's
  OutOfMemory,
  Initialize,    // the display device found nothing to show or failed (device_error())
  Running,
};
const char* display_step_name(SklDisplayStep step);

// Where the VBT came from (DisplaySkylakeAndLater 8.6.1).
enum class SklVbtSource : uint8_t { None, OpRegionRaw, OpRegionMailbox4 };

// The display version of a Gen9 platform: 10 on Gemini Lake, 9 on the others (DisplaySkylakeAndLater 1.2).
inline uint8_t display_version_of(const IntelSklIdentity& identity) { return identity.gemini_lake() ? 10 : 9; }

// The CPUID hypervisor bit (leaf 1, ECX bit 31).
[[nodiscard]] bool cpu_reports_hypervisor();

class IntelSklDisplay final : private intel_display_skl::IIntelDisplaySklHost,
                              private intel_display_skl::IFbcStolenMemory,
                              private intel_display_skl::IGtInterrupts,
                              private IIntelSklDisplayLink {
 public:
  IntelSklDisplay(const SklDisplayResources& resources, const SklDisplayOptions& options) : resources_(resources), options_(options) {}
  ~IntelSklDisplay() { stop(); }
  IntelSklDisplay(const IntelSklDisplay&) = delete;
  IntelSklDisplay& operator=(const IntelSklDisplay&) = delete;

  // Running when a picture is shown; any other step leaves nothing behind (the GT keeps running without a display).
  [[nodiscard]] SklDisplayStep start();
  // Unlinks from the GT, stops the device (the picture stays: DisplaySkylakeAndLater 7.3), frees the scan-out and every buffer.
  void stop();
  // DisplaySkylakeAndLater 15.3; the GT is suspended after and resumed before. False: the display failed.
  [[nodiscard]] bool suspend();
  [[nodiscard]] bool resume();

  SklDisplayStep step() const { return step_; }
  bool running() const { return step_ == SklDisplayStep::Running; }
  // The upper interfaces (null unless running).
  IGraphicsProcessingUnit* display() { return running() ? device_.get() : nullptr; }
  IPanelOutput* panel() { return running() && device_->has_panel_output() ? device_.get() : nullptr; }
  intel_display_skl::IntelDisplaySklDisplayDevice* device() { return device_.get(); }
  intel_display_skl::SklDisplayError device_error() const { return device_error_; }
  intel_display_skl::IdentifyStatus identify_status() const { return identify_status_; }
  const intel_display_skl::DisplayInfo& info() const { return info_; }
  intel_display_skl::PchType pch() const { return pch_; }
  SklVbtSource vbt_source() const { return vbt_source_; }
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
  // --- IIntelSklDisplayLink
  [[nodiscard]] bool display_interrupt() override;
  void display_service() override;

  [[nodiscard]] SklDisplayStep finish(SklDisplayStep step);
  [[nodiscard]] intel_display_skl::PchType find_pch() const;
  void find_opregion();
  void find_vbt();
  [[nodiscard]] bool vbt_candidate(driver::IRegisterSpace& space, uint64_t offset, uint32_t size);
  void load_dmc();
  void reset_stolen();
  void release_scanout();

  SklDisplayResources resources_;
  SklDisplayOptions options_;
  SklDisplayStep step_ = SklDisplayStep::None;
  intel_display_skl::DisplayInfo info_;
  intel_display_skl::PchType pch_ = intel_display_skl::PchType::None;
  intel_display_skl::IdentifyStatus identify_status_ = intel_display_skl::IdentifyStatus::Ok;
  intel_display_skl::SklDisplayError device_error_ = intel_display_skl::SklDisplayError::None;
  Optional<IntelSklConfigSpace> bridge_config_;
  driver::MmioRegisterSpace opregion_storage_, raw_vbt_storage_;
  Optional<intel_display_skl::IntelDisplaySklOpRegion> opregion_;
  driver::IRegisterSpace* opregion_space_ = nullptr;
  uint64_t opregion_physical_ = 0;
  Optional<ByteBuffer> vbt_, dmc_storage_;
  ConstByteView dmc_;
  SklVbtSource vbt_source_ = SklVbtSource::None;
  UniquePointer<intel_display_skl::IntelDisplaySklDisplayDevice> device_;
  // The scan-out (one buffer for the life of the display).
  driver::DmaBuffer scanout_;
  uint64_t scanout_ggtt_ = 0;
  bool scanout_bound_ = false;
  MmioRegion aperture_;
  bool write_combined_ = false;
  // FBC's stolen memory (offsets from the start of stolen memory).
  kernel::Mutex stolen_mutex_;
  RangeAllocator<kStolenRanges> stolen_;
  bool stolen_ready_ = false;   // under stolen_mutex_: there is stolen memory to hand out
  uint32_t stolen_live_ = 0;
  // The interrupt routine the display attached (atomic), and whether the GT calls this object.
  intel_display_skl::IIntelDisplaySklInterruptRoutine* routine_ = nullptr;
  bool linked_ = false;
  uint32_t deferred_ = 0;
};

}  // namespace hardware::intel_skl
