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

// The GSP-RM path of 7.4 (docs/Hardware/Nvidia/TuringAndLater.md; GspRm.md 7 to 7.6, 14.1, 15; status file item B7 and GspRm's integration
// request R3): what the family unit hands the GspRm unit's NvGspDevice, and what it does with the device's interrupt and events.
//
//   - The FWSEC inputs (GspRm request R2, booter chips Turing to Ada): the VBIOS is copied out of the board through the VideoBios unit's
//     PROM and PRAMIN sources (VideoBios.md 6), then its type 0xE0 images are concatenated in chain order (the EFI image between them is
//     left out), the PC-AT image's length and the u32 at +0 of BIT token 'p' (0x70) are taken. Hopper and Blackwell boot through the FSP
//     and need none of this.
//   - GspSystemInfo (GspRm.md 7.6): the three BAR addresses, the PCI location (segment 0: the bus interface carries none) and identity
//     (device, subsystem, revision read from the configuration space), maxUserVa, and bIsPrimary.
//   - NvTuringGsp owns the device and its inputs. start() boots it and registers the GSP's stall vector (the RM interrupt table's
//     MC_ENGINE_IDX_GSP entry) with the instance's interrupt path: the fast routine is NvGspDevice::service_interrupt() (registers only),
//     the deferred work drains the message queue when the routine saw SWGEN0. Events are counted, and those of the display's event
//     objects (HOTPLUG, DP IRQ) are handed to the display (item H3).
//   - Then the kernel channels (NvTuringGspHost, item E6) are started on the device's client: a failure there leaves GSP-RM running and
//     is reported by host_result(). RC_TRIGGERED for one of them kills it there. On the host the video engine and the display through
//     GSP-RM (NvTuringGspDisplay, item H3: its instance memory is the host's VRAM) are started after it and stopped before it, so a
//     suspend takes the display down (its channels' PUTs kept) and the resume brings it back.
//   - suspend()/resume() run 15.2/15.3 over INvGspPreservedMemory. The host's channels and VRAM objects are taken down before the suspend
//     and built again after the resume (as on the non-GSP path, item K2), so the preserved list this unit adds is empty and there is
//     nothing to copy: the non-WPR heap the GspRm unit preserves itself is all there is.
//   - A device left Failed (the GPU could not be brought down) keeps every buffer GSP was given: needs_reset() says so, and the owner
//     resets the function before it destroys the object (GspRm R3).
//
// Threading: start, stop, suspend and resume come from the instance's life-cycle path, one at a time. The fast routine runs in interrupt
// context, the work on the deferred thread (or from poll()); remove() in NvTuringIrq waits until neither is still running.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGspDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGspHost.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringPci.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoEngine.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_turing {

enum class NvTuringGspStatus : uint8_t {
  Ok,
  BadArgument,   // a service missing, or a call in the wrong state
  NoVbios,       // no source gave a VBIOS image with a valid chain (VideoBios.md 6)
  NoFwsec,       // the image has no type 0xE0 image, an incomplete one, no BIT, or no BIT 'p' pointer
  OutOfMemory,
  Boot,          // NvGspDevice::boot() failed (the device result says where)
  NoVector,      // GSP-RM's interrupt table has no GSP stall vector, or the interrupt path refused it
  NotRunning,    // suspend, resume or drain without a running (or suspended) device
  Power,         // unload, suspend or resume failed (the power result says where)
};
[[nodiscard]] const char* nv_turing_gsp_status_name(NvTuringGspStatus status);

// --- the FWSEC inputs (GspRm R2)

struct NvTuringFwsecInputs {
  uint64_t pcat_length = 0;     // bytes of the first (PC-AT) image
  uint32_t table_pointer = 0;   // BIT 'p' +0: the falcon application table, in the relocated address space of VideoBios.md 6
  uint32_t fwsec_images = 0;    // type 0xE0 images concatenated
};
// From a VBIOS image as the shadow gives it (the first image at offset 0): `section` receives the type 0xE0 images in chain order.
// NoVbios when the chain does not parse, NoFwsec as above, OutOfMemory when `section` cannot grow.
[[nodiscard]] NvTuringGspStatus nv_turing_fwsec_inputs(ConstByteView rom, ByteBuffer& section, NvTuringFwsecInputs* out);

// Copies the VBIOS out of the board (VideoBios.md 6: the PRAMIN copy, then the PROM window; the better score wins) into `rom`.
// `chipset` is BOOT_42's chipset. NoVbios when neither source gives an image.
[[nodiscard]] NvTuringGspStatus nv_turing_shadow_vbios(driver::IRegisterSpace& bar0, uint16_t chipset, allocators::IAllocator& allocator, ByteBuffer& rom);

// --- GspSystemInfo (GspRm.md 7.6)

// The host's top of user virtual address space (GspRm.md 7.6 maxUserVa): the lower half of 48-bit addresses, as the kernel's process
// address space (Process/AddressSpace.hpp kUserTop) uses it.
inline constexpr uint64_t kNvTuringHostUserTop = uint64_t{1} << 47;

// Fills `out` from the function's BARs, its location and its configuration space (+0x08 revision, +0x2c subsystem vendor, +0x2e
// subsystem device). bIsPrimary: a VGA-compatible display controller (class 0x03, subclass 0x00) that the firmware left decoding I/O
// space (`command` as the firmware left it, bit 0), which is the device the legacy VGA ranges go to. False for a device number above 31.
[[nodiscard]] bool nv_turing_gsp_system_info(const NvTuringPciBars& bars, const PciDeviceInfo& device, driver::IRegisterSpace& config,
                                             uint16_t command, nv_gsp::NvGspSystemInfoInput* out);

// --- the device

struct NvTuringGspSetup {
  const NvTuringChip* chip = nullptr;
  uint16_t chipset = 0;                         // BOOT_42's chipset, for the VBIOS sources
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  driver::IFirmwareSource* firmware = nullptr;
  driver::IRegisterSpace* pci_config = nullptr;  // GB20x resume (GspRm.md 15.3 step 2)
  nv_gsp::NvGspSystemInfoInput system;
  // Tests and a user's override: the VBIOS image to take FWSEC from instead of shadowing it from BAR0 (empty: shadow).
  ConstByteView vbios;
};

struct NvTuringGspResult {
  NvTuringGspStatus status = NvTuringGspStatus::Ok;
  nv_gsp::NvGspDeviceResult device;   // Boot
  nv_gsp::NvGspPowerResult power;     // Power
  bool ok() const { return status == NvTuringGspStatus::Ok; }
};

class NvTuringGsp final : private nv_gsp::INvGspDeviceEvents, private nv_gsp::INvGspPreservedMemory {
 public:
  explicit NvTuringGsp(const NvTuringGspSetup& setup) : setup_(setup), section_(*setup.allocator), rom_(*setup.allocator), host_(*setup.allocator) {}
  ~NvTuringGsp();
  NvTuringGsp(const NvTuringGsp&) = delete;
  NvTuringGsp& operator=(const NvTuringGsp&) = delete;

  // 7.4 steps 1 and 2 (the GFW wait is the instance's, before this): the FWSEC inputs on booter chips, the device, boot(), then the GSP
  // vector registered with `irq`. On a boot failure the device is destroyed when it left the GPU quiet, and kept (needs_reset()) when not.
  // A missing vector unloads GSP-RM again: without its interrupt the message queue is never drained.
  [[nodiscard]] NvTuringGspResult start(NvTuringIrq& irq);
  // 15.1: the vector removed, the device unloaded, then destroyed unless it is Failed.
  [[nodiscard]] NvTuringGspResult stop();
  // 15.2: the vector removed, then the suspend. A failure that left GSP-RM running registers the vector again.
  [[nodiscard]] NvTuringGspResult suspend();
  // 15.3 from Suspended, with the instance's (new) interrupt path.
  [[nodiscard]] NvTuringGspResult resume(NvTuringIrq& irq);
  // Destroys a device that is not Running (after the owner reset the GPU when needs_reset()).
  void discard();

  bool running() const { return device_ && device_->running(); }
  bool suspended() const { return device_ && device_->state() == nv_gsp::NvGspDeviceState::Suspended; }
  bool needs_reset() const { return device_ && device_->state() == nv_gsp::NvGspDeviceState::Failed; }
  nv_gsp::NvGspDevice* device() { return device_ ? device_.get() : nullptr; }
  const NvTuringFwsecInputs& fwsec() const { return fwsec_; }
  ConstByteView fwsec_section() const { return section_.view(); }
  uint32_t vector() const { return vector_; }
  bool attached() const { return irq_ != nullptr; }
  driver::IRegisterSpace* bar0() const { return setup_.bar0; }
  // The kernel channels on GSP-RM (null while they are not running) and how their start went.
  NvTuringGspHost* host() { return host_.running() ? &host_ : nullptr; }
  const NvTuringGspHostResult& host_result() const { return host_result_; }
  // The video engine (owned by the caller, outliving this object) that is started on the host's NVDEC0 channel after every start of
  // the host and stopped before every stop of it (13.1; GspRm.md 15.1 and 15.2). Set before start().
  void set_video(NvTuringGspVideoEngine* engine) { video_ = engine; }
  NvTuringFifoStatus video_result() const { return video_result_; }
  // The display (owned by the caller, outliving this object) started on the host after the video engine and stopped before it (H3). Set
  // before start(), and only for a chip whose display is not fused off (5.6). `backlight` is the platform's ACPI backlight table (may be
  // empty), kept by view.
  void set_display(NvTuringGspDisplay* display, ConstByteView backlight = ConstByteView()) { display_ = display, backlight_ = backlight; }
  nv_evo::NvEvoStatus display_result() const { return display_result_; }

  // What the events and the interrupt routine saw (read from any thread).
  uint64_t notifications() const { return __atomic_load_n(&notifications_, __ATOMIC_RELAXED); }
  uint64_t channel_errors() const { return __atomic_load_n(&channel_errors_, __ATOMIC_RELAXED); }
  uint64_t mmu_faults() const { return __atomic_load_n(&mmu_faults_, __ATOMIC_RELAXED); }
  uint64_t os_errors() const { return __atomic_load_n(&os_errors_, __ATOMIC_RELAXED); }
  uint32_t last_xid() const { return __atomic_load_n(&last_xid_, __ATOMIC_RELAXED); }
  uint64_t drains() const { return __atomic_load_n(&drains_, __ATOMIC_RELAXED); }
  uint64_t drain_failures() const { return __atomic_load_n(&drain_failures_, __ATOMIC_RELAXED); }
  uint32_t fault_bits() const { return __atomic_load_n(&fault_bits_, __ATOMIC_RELAXED); }   // GSP falcon causes the routine masked

 private:
  // INvGspDeviceEvents (the dispatching thread).
  void on_notification(const nv_gsp::NvGspRoutedEvent& event) override;
  void on_channel_error(uint32_t channel, const nv_gsp::NvGspRcTriggered& rc) override;
  void on_mmu_fault_queued() override;
  void on_os_error(const nv_gsp::NvGspOsErrorLog& log) override;
  // INvGspPreservedMemory: nothing of this unit's lives in VRAM on the GSP path yet (see the file comment).
  bool list_preserved_regions(List<nv_gsp::NvGspVramRegion>& out) override;
  bool save_objects() override { return true; }
  bool restore_objects() override { return true; }

  static bool fast(void* context, uint32_t vector);
  static void work(void* context, uint32_t vector);
  [[nodiscard]] NvTuringGspStatus prepare_fwsec();
  [[nodiscard]] bool attach(NvTuringIrq& irq);
  void detach();
  void start_host();
  void start_display();
  void stop_host();
  void abandon_host();

  NvTuringGspSetup setup_;
  ByteBuffer section_;   // the FWSEC section: NvGspDeviceConfig keeps a view of it for every unload and suspend (FWSEC-SB)
  ByteBuffer rom_;       // the VBIOS copy, only while the section is taken out of it
  NvTuringFwsecInputs fwsec_;
  UniquePointer<nv_gsp::NvGspDevice> device_;
  NvTuringGspHost host_;   // destroyed before the device (declared after it)
  NvTuringGspHostResult host_result_;
  NvTuringGspVideoEngine* video_ = nullptr;
  NvTuringFifoStatus video_result_ = NvTuringFifoStatus::Unsupported;
  NvTuringGspDisplay* display_ = nullptr;
  ConstByteView backlight_;
  Optional<NvTuringGspHostDisplayMemory> display_memory_;
  nv_evo::NvEvoStatus display_result_ = nv_evo::NvEvoStatus::Unsupported;
  NvTuringIrq* irq_ = nullptr;
  uint32_t vector_ = 0;
  // Written by the fast routine (interrupt context) and the work; kept off the line of the life-cycle fields above.
  alignas(kCacheLineBytes) uint32_t drain_pending_ = 0;
  uint32_t fault_bits_ = 0;
  uint64_t drains_ = 0, drain_failures_ = 0;
  alignas(kCacheLineBytes) uint64_t notifications_ = 0, channel_errors_ = 0, mmu_faults_ = 0, os_errors_ = 0;
  uint32_t last_xid_ = 0;
};

}  // namespace hardware::nv_turing
