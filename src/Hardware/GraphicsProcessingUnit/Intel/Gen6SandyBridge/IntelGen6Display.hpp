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

// The display of a Sandy Bridge graphics function (docs/Hardware/Intel/Gen6SandyBridge.md sections 12 and 14.4): the family unit's part
// of the PCH-split display engine that DisplayLegacy drives (docs/Hardware/Intel/DisplayLegacy.md).
//
// IntelGen6Display creates DisplayLegacy's display device for the chip (identify() and the PCH behind it, detect_pch()), and gives it
//  - the scan-out buffer (IIntelDisplayLegacyHost): one contiguous DMA buffer for the largest picture the configuration allows, bound in
//    the GGTT at the uncached level, in the mappable range, at the primary plane's alignment, linear, with a pitch of a multiple of 64
//    bytes (section 12: "uncached, X-tiled or linear, pitch a multiple of 64"). scanout_allowed() is that rule; the buffer is checked
//    against it before it is handed out. The CPU view is made write-combining through IRegisterMapper::combine_writes() where the
//    platform can (the display does not snoop: a write-back view would leave the CPU's writes in its caches);
//  - the display half of the shared interrupt (14.4 step 3): the GT's fast routine turns the master off, takes the GT bank, then calls
//    display_interrupt(), which runs the device's handler (DEIIR, and SDEIIR behind the PCH bit) with the master still off; the GT
//    routine then takes the PM bank and turns the master back on. The device's own config.gt stays null: the GT bank is not handed to
//    it twice. A display event sets a flag the thread half (service()) consumes.
//
// The master enable bit of DEIER is shared: DisplayLegacy writes DEIER = 0 when its interrupts are uninstalled (a failed bring-up,
// shutdown, suspend). IntelGen6Display turns the master back on through the GT afterwards, so the GT keeps its interrupts.
//
// The GT side is reached through IIntelGen6DisplayGt (IntelGen6DisplayGtLink over IntelGen6Gt), so that the display half is tested on
// DisplayLegacy's machine model without a whole GT.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen6 {

class IntelGen6Gt;

// Section 12: how a scan-out buffer may be mapped.
enum class ScanoutTiling : uint8_t { Linear, X, Y };
inline constexpr uint64_t kScanoutPitchAlignment = 64;
[[nodiscard]] bool scanout_allowed(intel_mem::CacheLevel cache, ScanoutTiling tiling, uint64_t pitch);
// The linear XRGB8888 pitch of `width` pixels (a multiple of 64 bytes, as DisplayLegacy's mode set computes it); 0 for width 0.
[[nodiscard]] uint64_t scanout_pitch(uint32_t width);

// What the display needs of the GT.
class IIntelGen6DisplayGt {
 public:
  // A contiguous range bound in the GGTT (`placement.cache` is the level). Status of the GT's bind.
  [[nodiscard]] virtual intel_mem::MemStatus bind_scanout(uint64_t physical, uint64_t bytes, const intel_mem::GgttPlacement& placement,
                                                          uint64_t* address) = 0;
  [[nodiscard]] virtual intel_mem::MemStatus unbind_scanout(uint64_t address, uint64_t bytes) = 0;
  // The display half of the shared interrupt (null: detached).
  virtual void attach_display(IIntelGen6DisplayInterrupt* display) = 0;
  // DEIER bit 31 (read-modify-write).
  [[nodiscard]] virtual intel_mem::MemStatus set_master(bool on) = 0;

 protected:
  IIntelGen6DisplayGt() = default;
  ~IIntelGen6DisplayGt() = default;
};

class IntelGen6DisplayGtLink final : public IIntelGen6DisplayGt {
 public:
  explicit IntelGen6DisplayGtLink(IntelGen6Gt& gt) : gt_(gt) {}
  [[nodiscard]] intel_mem::MemStatus bind_scanout(uint64_t physical, uint64_t bytes, const intel_mem::GgttPlacement& placement,
                                                  uint64_t* address) override;
  [[nodiscard]] intel_mem::MemStatus unbind_scanout(uint64_t address, uint64_t bytes) override;
  void attach_display(IIntelGen6DisplayInterrupt* display) override;
  [[nodiscard]] intel_mem::MemStatus set_master(bool on) override;

 private:
  IntelGen6Gt& gt_;
};

struct Gen6DisplayConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* registers = nullptr;   // BAR 0's register half (the display registers are in it)
  driver::ITimeSource* time = nullptr;
  const IPciBus* pci = nullptr;                  // the ISA bridge (the PCH, DisplayLegacy 1.4) and the display function's straps
  PciAddress device{0, 2, 0};
  uint16_t device_id = 0;                        // the graphics function's device ID (DisplayLegacy 1.2)
  IIntelGen6DisplayGt* gt = nullptr;
  IRegisterMapper* mapper = nullptr;             // combine_writes() for the CPU view (null: the view stays write-back, see above)
  uint32_t max_width = 2560, max_height = 1600;  // the scan-out buffer's size (the largest DisplayPort mode of the PCH ports)
  bool vtd = false;                              // an IOMMU translates display reads (DisplayLegacy section 9's alignment)
  const char* name = "Intel Sandy Bridge display";
};

enum class Gen6DisplayError : uint8_t {
  None,
  BadConfig,       // a pointer missing, or a size of 0
  NotSandyBridge,  // the device ID is not a Sandy Bridge display (DisplayLegacy identify())
  NoPch,           // no Cougar Point (or virtual) PCH found: the PCH-split display has no ports without it
  OutOfMemory,
  Device,          // the device's initialize() failed (device_error())
  WrongState,
};
[[nodiscard]] const char* gen6_display_error_name(Gen6DisplayError error);

class IntelGen6Display final : public intel_display_legacy::IIntelDisplayLegacyHost, public IIntelGen6DisplayInterrupt {
 public:
  explicit IntelGen6Display(const Gen6DisplayConfig& config) : config_(config) {}
  ~IntelGen6Display() {
    stop();
    release_scanout();
  }
  IntelGen6Display(const IntelGen6Display&) = delete;
  IntelGen6Display& operator=(const IntelGen6Display&) = delete;

  // Identify, create the device, run its bring-up (DisplayLegacy 7.1), attach it to the shared interrupt. On failure nothing stays
  // attached, the scan-out buffer is given back and the GT's master enable is on again.
  [[nodiscard]] Gen6DisplayError start();
  // Detach, the device's shutdown (the picture stays), master back on. The scan-out buffer stays bound while the planes may read it
  // (until the object is destroyed).
  void stop();
  [[nodiscard]] bool running() const { return running_; }

  // DisplayLegacy 15.7, around the GT's own suspend and resume (suspend before the GT's, resume after it).
  [[nodiscard]] Gen6DisplayError suspend();
  [[nodiscard]] Gen6DisplayError resume();
  // After a GT reset (Gen6SandyBridge 15.5): the display is not lost on Sandy Bridge (DisplayLegacy 14.1); the device checks itself.
  [[nodiscard]] Gen6DisplayError after_gt_reset();

  // IIntelGen6DisplayInterrupt: the fast routine's step 3.
  bool display_interrupt() override;
  // The thread half: true once after display_interrupt() saw an event.
  [[nodiscard]] bool take_service_request() { return __atomic_exchange_n(&service_requested_, false, __ATOMIC_ACQ_REL); }
  // The device's thread half (hotplug re-detection). Returns whether a connector changed.
  bool service();

  // IIntelDisplayLegacyHost.
  [[nodiscard]] bool scanout(intel_display_legacy::ScanoutMemory* out) override;

  // The display object offered upward (null unless running).
  [[nodiscard]] intel_display_legacy::IntelDisplayLegacyDisplayDevice* device() { return running_ ? device_.get() : nullptr; }
  [[nodiscard]] const intel_display_legacy::Chip& chip() const { return chip_; }
  [[nodiscard]] Gen6DisplayError last_error() const { return error_; }
  [[nodiscard]] intel_display_legacy::LegacyDisplayError device_error() const { return device_error_; }
  [[nodiscard]] uint64_t scanout_ggtt() const { return scanout_ggtt_; }
  [[nodiscard]] uint64_t scanout_bytes() const { return scanout_.size(); }
  [[nodiscard]] bool write_combining() const { return write_combining_; }

 private:
  [[nodiscard]] Gen6DisplayError fail(Gen6DisplayError error);
  void release_scanout();
  void master_on();

  Gen6DisplayConfig config_;
  intel_display_legacy::Chip chip_;
  UniquePointer<intel_display_legacy::IntelDisplayLegacyDisplayDevice> device_;
  driver::DmaBuffer scanout_;
  uint64_t scanout_ggtt_ = 0;
  bool bound_ = false, write_combining_ = false, running_ = false, attached_ = false;
  bool service_requested_ = false;   // atomic: set by the fast routine
  Gen6DisplayError error_ = Gen6DisplayError::None;
  intel_display_legacy::LegacyDisplayError device_error_ = intel_display_legacy::LegacyDisplayError::None;
};

}  // namespace hardware::intel_gen6
