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

// The display of a Gen8 graphics function (docs/Hardware/Intel/Gen8Broadwell.md 7 step 3, 12, 14.4): the family unit's part of the
// display engine that the DisplayLegacy unit drives (docs/Hardware/Intel/DisplayLegacy.md): the Haswell-style DDI display of
// Broadwell behind its Lynx Point LP / Wildcat Point PCH, and the Valleyview-style display of Cherryview.
//
// IntelGen8Display creates DisplayLegacy's display device for the chip (identify(), and detect_pch() on Broadwell) and gives it
//  - the scan-out buffer (IIntelDisplayLegacyHost): one contiguous DMA buffer for the largest picture of the configuration, bound in
//    the GGTT in the mappable range at the primary plane's alignment, linear, with a pitch of a multiple of 64 bytes. Section 12: "X-tiled
//    or linear on Gen8, mapped with the display/write-through cache level, and on parts with eDRAM the eLLC target", which is PAT entry 2
//    (CacheLevel::DisplayWriteThrough, 9.3/9.4: write-through, eLLC on Broadwell). scanout_allowed() is that rule; the buffer is checked
//    against it before it is handed out. The CPU view is made write-combining through IRegisterMapper::combine_writes() where the
//    platform can (the display reads memory, not the CPU's caches);
//  - the GT half of the shared interrupt: on both platforms the display handler owns GEN8_MASTER_IRQ (14.4) and calls the GT's
//    IGtInterrupts (IntelGen8Interrupts::gt_interrupt) with the master value at its place in the order (Broadwell: GT banks, then the DE
//    pipe, port, misc and PCH banks; Cherryview: master and VLV_IER off, GT, VLV_IIR acknowledged, both restored). The GT runs with
//    standalone interrupts off while the display is up; when the display stops (its uninstall writes the master register 0) the GT is
//    switched back to standalone (IntelGen8Gt::set_standalone_interrupts), which resets the display banks and sets the master enable.
//
// gen8_read_firmware_scanout() reads the primary planes the firmware left lit (7 step 3) so the instance keeps their GGTT range off the
// scratch page during the GT's bring-up; the display then shows its own buffer.
//
// The GT side is reached through IIntelGen8DisplayGt (IntelGen8DisplayGtLink over IntelGen8Gt), so the display is tested on
// DisplayLegacy's machine model without a whole GT.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8DisplayPart.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen8 {

// Section 12: how a scan-out buffer may be mapped on Gen8.
enum class ScanoutTiling : uint8_t { Linear, X, Y };
inline constexpr uint64_t kScanoutPitchAlignment = 64;
[[nodiscard]] bool scanout_allowed(intel_mem::CacheLevel cache, ScanoutTiling tiling, uint64_t pitch);
// The linear XRGB8888 pitch of `width` pixels (a multiple of 64 bytes); 0 for width 0.
[[nodiscard]] uint64_t scanout_pitch(uint32_t width);

// 7 step 3: the primary planes of every pipe of `chip` (DSPCNTR bit 31 enable, bit 10 X tiling, DSPSTRIDE, DSPSURF, PIPESRC; DSPOFFSET
// on Broadwell, DSPLINOFF / DSPTILEOFF on Cherryview, at DisplayLegacy's register addresses for the platform) read through BAR 0. The
// result covers every lit plane whose range lies inside `address_space` (from the lowest start to the highest end, page aligned).
// A plane reading all-ones (the device does not answer) or with a stride of 0 is skipped.
[[nodiscard]] Gen8FirmwareScanout gen8_read_firmware_scanout(driver::IRegisterSpace& registers, const intel_display_legacy::Chip& chip,
                                                             uint64_t address_space);

// What the display needs of the GT.
class IIntelGen8DisplayGt {
 public:
  // A contiguous range bound in the GGTT (`placement.cache` is the level). Status of the GT's allocation and bind.
  [[nodiscard]] virtual intel_mem::MemStatus bind_scanout(uint64_t physical, uint64_t bytes, const intel_mem::GgttPlacement& placement,
                                                          uint64_t* address) = 0;
  [[nodiscard]] virtual intel_mem::MemStatus unbind_scanout(uint64_t address) = 0;
  // The GT half of the shared interrupt that the display handler calls.
  virtual intel_display_legacy::IGtInterrupts& gt_interrupts() = 0;
  // IntelGen8Gt::set_standalone_interrupts.
  [[nodiscard]] virtual intel_mem::MemStatus set_standalone_interrupts(bool standalone) = 0;

 protected:
  IIntelGen8DisplayGt() = default;
  ~IIntelGen8DisplayGt() = default;
};

class IntelGen8DisplayGtLink final : public IIntelGen8DisplayGt {
 public:
  explicit IntelGen8DisplayGtLink(IntelGen8Gt& gt) : gt_(gt) {}
  [[nodiscard]] intel_mem::MemStatus bind_scanout(uint64_t physical, uint64_t bytes, const intel_mem::GgttPlacement& placement,
                                                  uint64_t* address) override;
  [[nodiscard]] intel_mem::MemStatus unbind_scanout(uint64_t address) override;
  intel_display_legacy::IGtInterrupts& gt_interrupts() override;
  [[nodiscard]] intel_mem::MemStatus set_standalone_interrupts(bool standalone) override;

 private:
  IntelGen8Gt& gt_;
};

struct Gen8DisplayConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* registers = nullptr;   // BAR 0's register half (the display registers are in it)
  driver::ITimeSource* time = nullptr;
  const IPciBus* pci = nullptr;                  // the ISA bridge (the PCH, DisplayLegacy 1.4) and the display function's straps
  PciAddress device{0, 2, 0};
  uint16_t device_id = 0;                        // the graphics function's device ID (DisplayLegacy 1.2)
  IRegisterMapper* mapper = nullptr;             // combine_writes() for the CPU view (null: the view stays write-back)
  uint32_t max_width = 3840, max_height = 2160;  // the scan-out buffer's size (the largest mode of Broadwell's DisplayPort and HDMI)
  bool vtd = false;                              // an IOMMU translates display reads (DisplayLegacy section 9's alignment)
  const char* name = "Intel Gen8 display";
};

enum class Gen8DisplayError : uint8_t {
  None,
  BadConfig,    // a pointer missing, or a size of 0
  NotGen8,      // the device ID is not a Broadwell or Cherryview display (DisplayLegacy identify())
  NoPch,        // Broadwell without a Lynx Point / Wildcat Point PCH: the DDI display has no south ports or reference clock without it
  OutOfMemory,
  Gt,           // the GT did not take or give back the master register (device gone)
  Device,       // the device's initialize(), suspend() or resume() failed (device_error())
  WrongState,
};
[[nodiscard]] const char* gen8_display_error_name(Gen8DisplayError error);

class IntelGen8Display final : public intel_display_legacy::IIntelDisplayLegacyHost, public IIntelGen8DisplayPart {
 public:
  explicit IntelGen8Display(const Gen8DisplayConfig& config) : config_(config) {}
  ~IntelGen8Display() override {
    stop();
    release_scanout();
  }
  IntelGen8Display(const IntelGen8Display&) = delete;
  IntelGen8Display& operator=(const IntelGen8Display&) = delete;

  // Identify, take the master register from the GT, create the device and run its bring-up (DisplayLegacy 7.1, which installs the
  // interrupts with the GT's half and sets the master enable). On failure nothing stays, the scan-out buffer is given back and the GT
  // owns the master register again.
  [[nodiscard]] Gen8DisplayError start_on(IIntelGen8DisplayGt& gt);
  // The device's shutdown (the picture stays; its uninstall writes the master register 0), then the master register back to the GT.
  // The scan-out buffer stays bound while the planes may read it (until the object is destroyed).
  void stop() override;
  bool running() const override { return running_; }
  // DisplayLegacy 15.7, around the GT's own suspend and resume (suspend before the GT's, resume after it). The GT keeps its
  // display-owned mode across them: the GT's 14.3 setup on resume leaves the master 0 and the display's install sets it.
  [[nodiscard]] Gen8DisplayError suspend_display();
  [[nodiscard]] Gen8DisplayError resume_display();

  // IIntelGen8DisplayPart.
  Gen8FirmwareScanout firmware_scanout() override;
  [[nodiscard]] bool start(IntelGen8Gt& gt) override;
  [[nodiscard]] bool suspend() override { return suspend_display() == Gen8DisplayError::None; }
  [[nodiscard]] bool resume() override { return resume_display() == Gen8DisplayError::None; }
  [[nodiscard]] bool handle_interrupt() override;
  [[nodiscard]] bool take_service_request() override { return __atomic_exchange_n(&service_requested_, false, __ATOMIC_ACQ_REL); }
  bool service() override;
  IGraphicsProcessingUnit* device() override { return running_ ? device_.get() : nullptr; }
  const char* error() const override { return gen8_display_error_name(error_); }

  // IIntelDisplayLegacyHost.
  [[nodiscard]] bool scanout(intel_display_legacy::ScanoutMemory* out) override;

  [[nodiscard]] intel_display_legacy::IntelDisplayLegacyDisplayDevice* display_device() { return running_ ? device_.get() : nullptr; }
  [[nodiscard]] const intel_display_legacy::Chip& chip() const { return chip_; }
  [[nodiscard]] Gen8DisplayError last_error() const { return error_; }
  [[nodiscard]] intel_display_legacy::LegacyDisplayError device_error() const { return device_error_; }
  [[nodiscard]] uint64_t scanout_ggtt() const { return scanout_ggtt_; }
  [[nodiscard]] uint64_t scanout_bytes() const { return scanout_.size(); }
  [[nodiscard]] bool write_combining() const { return write_combining_; }

 private:
  [[nodiscard]] Gen8DisplayError fail(Gen8DisplayError error);
  [[nodiscard]] Optional<intel_display_legacy::Chip> identify_chip() const;
  void release_scanout();
  void give_back_master();

  Gen8DisplayConfig config_;
  IIntelGen8DisplayGt* gt_ = nullptr;
  Optional<IntelGen8DisplayGtLink> link_;
  intel_display_legacy::Chip chip_;
  UniquePointer<intel_display_legacy::IntelDisplayLegacyDisplayDevice> device_;
  driver::DmaBuffer scanout_;
  uint64_t scanout_ggtt_ = 0;
  bool bound_ = false, write_combining_ = false, running_ = false;
  bool service_requested_ = false;   // atomic: set by the fast routine
  Gen8DisplayError error_ = Gen8DisplayError::None;
  intel_display_legacy::LegacyDisplayError device_error_ = intel_display_legacy::LegacyDisplayError::None;
};

// The instance's display factory (Gen8DisplayFactory): an IntelGen8Display for the context. Null when memory runs out.
UniquePointer<IIntelGen8DisplayPart> gen8_make_display(const Gen8DisplayContext& context);

}  // namespace hardware::intel_gen8
