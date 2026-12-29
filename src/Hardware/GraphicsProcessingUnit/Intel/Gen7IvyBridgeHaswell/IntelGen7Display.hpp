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

// The display of an Ivy Bridge, Haswell or Bay Trail graphics function (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md sections 1, 9, 12,
// 14 and 16): the family unit's part of the display engine that DisplayLegacy drives (docs/Hardware/Intel/DisplayLegacy.md).
//
// IntelGen7Display creates DisplayLegacy's display device for the chip (identify(), and detect_pch() for the south display of Ivy Bridge
// and Haswell; Bay Trail has its display in the SoC at 0x180000) and gives it
//  - the register BAR: the unit's serialized BAR 0 (section 16's concurrent-MMIO quirk covers the display registers as well);
//  - the scan-out buffer (IIntelDisplayLegacyHost): one contiguous buffer for the largest picture of the configuration, bound in the
//    mappable GGTT at the primary plane's alignment, linear, with a pitch of a multiple of 64 bytes, at the chip's scan-out cache
//    level (section 9: uncached on Ivy Bridge and Bay Trail and on Haswell without eDRAM, write-through in eDRAM and LLC on Haswell
//    eDRAM parts). scanout_allowed() is section 12's rule; the buffer is checked against it before it is handed out. The CPU view is
//    made write-combining through IRegisterMapper::combine_writes() where the platform can (the display does not snoop);
//  - the GT half of the shared interrupt: the unit's IntelGen7Interrupts as DisplayLegacy's IGtInterrupts. After the bring-up installed
//    the display's interrupts the tree is handed to DisplayLegacy (IntelGen7Interrupts::give_tree_to_display): its handler is the
//    handler of section 14 and calls the GT step itself. The handler runs in the GT's thread half (display_interrupt(), called by
//    IntelGen7Device::service()), never in the interrupt routine: DisplayLegacy waits for the serialized BAR, which the routine must not.
//    Whenever DisplayLegacy uninstalls its interrupts (DEIER = 0 / VLV_MASTER_IER = 0: a failed bring-up, stop, suspend) the tree goes
//    back to the GT, which clears the display sets and turns the master on again, so the GT keeps its interrupts.
//
// Refused:
//  - the Quanta board of section 1 (no display outputs): NoOutputs;
//  - Bay Trail unless `shared_sideband` is set: DisplayLegacy's device makes its own IOSF sideband transport (Sideband, with its own
//    lock) while the GT's RPS work talks to the Punit and the CCK through the unit's; two transports on one doorbell would interleave
//    transactions (status file: integration request, DisplayDeviceConfig taking the family unit's Sideband). Haswell's pcode mailbox
//    is shared the same way, but the GT uses it only during its bring-up and resume (the RPS limits and the ring/IA table), which run
//    before the display's, never concurrently with it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen7 {

// Section 12: how a scan-out buffer may be mapped.
enum class ScanoutTiling : uint8_t { Linear, X, Y };
inline constexpr uint64_t kScanoutPitchAlignment = 64;
// Section 12 with section 9's level: the chip's scan-out cache level, linear or X-tiled, a non-zero pitch of a multiple of 64 bytes.
[[nodiscard]] bool scanout_allowed(const Gen7Variant& variant, intel_mem::CacheLevel cache, ScanoutTiling tiling, uint64_t pitch);
// The linear XRGB8888 pitch of `width` pixels (a multiple of 64 bytes, as DisplayLegacy's mode set computes it); 0 for width 0.
[[nodiscard]] uint64_t scanout_pitch(uint32_t width);
// DisplayLegacy's platform for the chip.
[[nodiscard]] intel_display_legacy::Platform display_platform(const Gen7Variant& variant);

// What the display needs of the GT.
class IIntelGen7DisplayGt {
 public:
  // IntelGen7Device::allocate_scanout / release_object.
  [[nodiscard]] virtual intel_mem::MemStatus allocate_scanout(uint32_t bytes, uint64_t alignment, Gen7GgttObject* out, uint64_t* bus) = 0;
  virtual void release_scanout(const Gen7GgttObject& object) = 0;
  // IntelGen7Device::attach_display / detach_display / release_display_tree.
  [[nodiscard]] virtual intel_mem::MemStatus attach(IIntelGen7DisplayHandler& handler) = 0;
  virtual void detach() = 0;
  [[nodiscard]] virtual intel_mem::MemStatus release_tree() = 0;
  // The GT step of DisplayLegacy's handler.
  virtual intel_display_legacy::IGtInterrupts* gt_interrupts() = 0;

 protected:
  IIntelGen7DisplayGt() = default;
  ~IIntelGen7DisplayGt() = default;
};

class IntelGen7DisplayGtLink final : public IIntelGen7DisplayGt {
 public:
  explicit IntelGen7DisplayGtLink(IntelGen7Device& device) : device_(device) {}
  [[nodiscard]] intel_mem::MemStatus allocate_scanout(uint32_t bytes, uint64_t alignment, Gen7GgttObject* out, uint64_t* bus) override {
    return device_.allocate_scanout(bytes, alignment, out, bus);
  }
  void release_scanout(const Gen7GgttObject& object) override { device_.release_object(object); }
  [[nodiscard]] intel_mem::MemStatus attach(IIntelGen7DisplayHandler& handler) override { return device_.attach_display(handler); }
  void detach() override { device_.detach_display(); }
  [[nodiscard]] intel_mem::MemStatus release_tree() override { return device_.release_display_tree(); }
  intel_display_legacy::IGtInterrupts* gt_interrupts() override { return device_.interrupts(); }

 private:
  IntelGen7Device& device_;
};

struct Gen7DisplayConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* registers = nullptr;   // the unit's serialized BAR 0, register half (the display registers are in it)
  driver::ITimeSource* time = nullptr;
  const IPciBus* pci = nullptr;                  // the ISA bridge (the PCH, DisplayLegacy 1.4) and the display function's straps
  PciAddress device{0, 2, 0};
  Gen7Variant variant;                           // identify() of section 1 (the device ID, the Quanta board, eDRAM)
  IIntelGen7DisplayGt* gt = nullptr;
  IRegisterMapper* mapper = nullptr;             // combine_writes() for the CPU view (null: the view stays write-back)
  const intel_display_legacy::VbtInfo* vbt = nullptr;   // DisplayLegacy section 8 (null: the platform's defaults)
  uint32_t max_width = 2560, max_height = 1600;  // the scan-out buffer's size (the largest DisplayPort mode of these chips' ports)
  bool vtd = false;                              // an IOMMU translates display reads (DisplayLegacy section 9's alignment)
  bool shared_sideband = false;                  // Bay Trail: see the top of the file
  const char* name = "Intel Gen7 display";
};

enum class Gen7DisplayError : uint8_t {
  None,
  BadConfig,       // a pointer missing, or a size of 0
  NoOutputs,       // the Quanta board (section 1)
  NotIdentified,   // DisplayLegacy does not know the device ID as this chip's display
  NoPch,           // Ivy Bridge / Haswell: no Panther / Cougar / Lynx Point PCH found, so no south ports
  SharedSideband,  // Bay Trail without a shared IOSF transport (see the top of the file)
  OutOfMemory,
  Device,          // the device's initialize(), suspend(), resume() or recovery failed (device_error())
  Gt,              // the GT refused the attachment or the tree (gt_status())
  WrongState,
};
[[nodiscard]] const char* gen7_display_error_name(Gen7DisplayError error);

class IntelGen7Display final : public intel_display_legacy::IIntelDisplayLegacyHost, public IIntelGen7DisplayHandler {
 public:
  explicit IntelGen7Display(const Gen7DisplayConfig& config) : config_(config) {}
  ~IntelGen7Display() {
    stop();
    release_scanout();
  }
  IntelGen7Display(const IntelGen7Display&) = delete;
  IntelGen7Display& operator=(const IntelGen7Display&) = delete;

  // Identify, create the device, run its bring-up (DisplayLegacy 7.1), hand it the interrupt tree. On failure nothing stays attached,
  // the scan-out buffer is given back and the GT owns the tree with its master enable on.
  [[nodiscard]] Gen7DisplayError start();
  // Detach, the device's shutdown (the picture stays), the tree back to the GT. The scan-out buffer stays bound while the planes may
  // read it (until the object is destroyed).
  void stop();
  [[nodiscard]] bool running() const { return running_; }

  // DisplayLegacy 15.7 around the GT's own suspend and resume (suspend before the GT's, resume after it). Between the two the GT owns
  // the tree. A resume whose attachment the GT refused leaves the display running on the GT's tree (Gt); it may be suspended again.
  [[nodiscard]] Gen7DisplayError suspend();
  [[nodiscard]] Gen7DisplayError resume();
  // After a full GT reset (section 15: GDRST does not reset the display): the device checks itself (DisplayLegacy 14.1).
  [[nodiscard]] Gen7DisplayError after_gt_reset();

  // IIntelGen7DisplayHandler: DisplayLegacy's handler, from the GT's thread half.
  bool display_interrupt() override;
  // True once after display_interrupt() saw an event.
  [[nodiscard]] bool take_service_request() { return __atomic_exchange_n(&service_requested_, false, __ATOMIC_ACQ_REL); }
  // The device's thread half (hotplug re-detection, DisplayPort short pulses). Returns whether a connector changed.
  bool service();

  // IIntelDisplayLegacyHost.
  [[nodiscard]] bool scanout(intel_display_legacy::ScanoutMemory* out) override;

  // The display object offered upward (null unless running).
  [[nodiscard]] intel_display_legacy::IntelDisplayLegacyDisplayDevice* device() { return running_ ? device_.get() : nullptr; }
  [[nodiscard]] const intel_display_legacy::Chip& chip() const { return chip_; }
  [[nodiscard]] Gen7DisplayError last_error() const { return error_; }
  [[nodiscard]] intel_display_legacy::LegacyDisplayError device_error() const { return device_error_; }
  [[nodiscard]] intel_mem::MemStatus gt_status() const { return gt_status_; }
  [[nodiscard]] uint64_t scanout_ggtt() const { return bound_ ? scanout_.ggtt : 0; }
  [[nodiscard]] uint64_t scanout_bytes() const { return bound_ ? scanout_.cpu.size() : 0; }
  [[nodiscard]] intel_mem::CacheLevel scanout_cache() const { return scanout_cache_level(config_.variant); }
  [[nodiscard]] bool write_combining() const { return write_combining_; }

 private:
  [[nodiscard]] Gen7DisplayError fail(Gen7DisplayError error);
  [[nodiscard]] Gen7DisplayError device_failed();
  void release_scanout();
  void return_tree();

  Gen7DisplayConfig config_;
  intel_display_legacy::Chip chip_;
  UniquePointer<intel_display_legacy::IntelDisplayLegacyDisplayDevice> device_;
  Gen7GgttObject scanout_;
  bool bound_ = false, write_combining_ = false, running_ = false, attached_ = false, suspended_ = false;
  bool service_requested_ = false;   // atomic: set by the handler
  Gen7DisplayError error_ = Gen7DisplayError::None;
  intel_display_legacy::LegacyDisplayError device_error_ = intel_display_legacy::LegacyDisplayError::None;
  intel_mem::MemStatus gt_status_ = intel_mem::MemStatus::Ok;
};

}  // namespace hardware::intel_gen7
