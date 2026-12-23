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

// The library interface of the unit (docs/Hardware/Nvidia/GspRm.md sections 7, 7.5, 14, 15; status file item J1): one GPU running GSP-RM, as
// the TuringAndLater family unit uses it. NvGspDevice owns everything the firmware reads from host memory and drives the whole life cycle:
//
//   boot()       7.1 to 7.5: identification (BOOT_42), the GFW boot wait, the WPR2 check, the flush page, the firmware files of the preferred
//                version (570.144, then 535.113.01 where the chip has it), the WPR2 layout and GspFwWprMeta, the radix-3 RM image, the libos
//                arguments, logs and queues, the two boot RPCs, the booter boot (FWSEC-FRTS, scrubber, booter_load) or the FSP chain of trust,
//                INIT_DONE with the CPU sequencer, post-init, the boot-only memory freed (7.5 step 5), and the host's client, device and
//                subdevice (7.5 step 6).
//   unload()     15.1, then every buffer given back.
//   suspend() / resume()   15.2 and 15.3 over the kept queues, libos page, flush page and FSP boot parameters.
//   service_interrupt() / drain()   the GSP vector's routine (interrupt handler) and its thread half (14.1).
//
// Events (14.2) are decoded by the unit and handed to the family unit's INvGspDeviceEvents: notifications routed to the event objects of
// the device's client (14.3), channel errors matched to the channels the family registered in channels() (15.4), MMU faults and Xid logs.
//
// A boot that fails after the firmware started is undone as far as the GPU allows: on booter chips the booter teardown (15.1 step 4) brings
// WPR2 down; once the RISC-V core runs GSP-RM it is unloaded first (15.1). Only when that leaves the GPU quiet (WPR2 down on booter chips, the RISC-V core
// halted on FMC chips) is the memory released; otherwise the device is Failed: GSP may still read or write the host memory it was given, so
// that memory stays allocated until the object is destroyed, which the owner does only after a function-level or bus reset of the GPU.
//
// Threading: boot, unload, suspend and resume are called by one thread at a time (the owner's life-cycle path), never while other threads use
// rpc() or client(). Between boot and unload, rpc(), client() and drain() may be used from several threads (NvGspRpc and NvGspRmClient lock
// themselves); service_interrupt() runs in the interrupt handler (registers only). The event handler is called on the dispatching thread.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBootRpc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChannelErrors.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspPostInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspPower.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRadix3.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_gsp {

// --- the firmware files (8.1)

// The files of one version for one chip, read from the firmware source and parsed. The parsed structures are views into the file buffers,
// which the set owns: they stay valid until release() or the next load().
class NvGspFirmwareSet {
 public:
  explicit NvGspFirmwareSet(allocators::IAllocator& allocator) : allocator_(allocator) {}
  NvGspFirmwareSet(const NvGspFirmwareSet&) = delete;
  NvGspFirmwareSet& operator=(const NvGspFirmwareSet&) = delete;

  // Reads and parses every file `chip` needs with `version`: gsp and bootloader; booter_load and booter_unload (Turing to Ada); fmc (FMC
  // chips); the generic falcon bootloader for FWSEC with descriptor v2 (Turing and GA100: gen_bootloader-570.144.bin, else acr/bl.bin);
  // the scrubber when it exists (AD10x, 570.144; whether it is needed is decided by the layout). On failure `missing` names the file that
  // was absent or malformed and `error` says how (None for an absent file); nothing stays loaded.
  [[nodiscard]] bool load(driver::IFirmwareSource& source, const NvGspChip& chip, NvGspVersion version, NvGspFirmwareName* missing, NvGspFirmwareError* error);
  void release();
  // The RM image file is needed only until its sections are copied into DMA memory (7.5 step 5); the rest stays for unload and resume.
  void release_boot_files();

  bool loaded() const { return loaded_; }
  NvGspVersion version() const { return version_; }
  const NvGspRmImage& rm() const { return rm_; }
  const NvGspBootloader& bootloader() const { return bootloader_; }
  const NvGspHsImage& booter_load() const { return booter_load_; }
  const NvGspHsImage& booter_unload() const { return booter_unload_; }
  const NvGspFmcImage& fmc() const { return fmc_; }
  const NvGspGenericBootloader* generic_bootloader() const { return has_generic_bootloader_ ? &generic_bootloader_ : nullptr; }
  const NvGspHsImage* scrubber() const { return has_scrubber_ ? &scrubber_ : nullptr; }

 private:
  // Each file in its own buffer, so that the large RM image can be given back on its own after the boot.
  allocators::IAllocator& allocator_;
  UniquePointer<ByteBuffer> rm_file_, bootloader_file_, booter_load_file_, booter_unload_file_, fmc_file_, generic_bootloader_file_, scrubber_file_;
  NvGspRmImage rm_;
  NvGspBootloader bootloader_;
  NvGspHsImage booter_load_, booter_unload_, scrubber_;
  NvGspFmcImage fmc_;
  NvGspGenericBootloader generic_bootloader_;
  NvGspVersion version_ = NvGspVersion::R570;
  bool has_generic_bootloader_ = false, has_scrubber_ = false, loaded_ = false;
};

// --- events for the family unit

class INvGspDeviceEvents {
 public:
  // A POST_EVENT that names one of the device client's event objects (14.3): hotplug, DP IRQ and the other notifiers registered with
  // NvGspRmClient::alloc_event. `event.data` is valid only during the call.
  virtual void on_notification(const NvGspRoutedEvent& event) = 0;
  // RC_TRIGGERED for a channel in channels(): it is marked dead there; channels().free_dead() frees it (15.4). `channel` is its handle.
  virtual void on_channel_error(uint32_t channel, const NvGspRcTriggered& rc) = 0;
  virtual void on_mmu_fault_queued() = 0;
  virtual void on_os_error(const NvGspOsErrorLog& log) = 0;

 protected:
  ~INvGspDeviceEvents() = default;
};

// --- configuration and results

// The services and views named here must outlive the device (it keeps the pointers and views, the FWSEC section included: FWSEC-SB runs
// again at every unload and suspend).
struct NvGspDeviceConfig {
  driver::IRegisterSpace* bar0 = nullptr;      // the GPU's BAR0 (16 MiB)
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  driver::IFirmwareSource* firmware = nullptr;
  // GB20x: the device's PCI configuration space, read on resume before BAR0 (15.3 step 2). Unused on other chips.
  driver::IRegisterSpace* pci_config = nullptr;
  // GspSystemInfo (7.6): the BAR addresses, PCI identity and ACPI results.
  NvGspSystemInfoInput system;
  // Extra registry DWORDs in nouveau's "key=value;key=value" form (7.6), on top of the three defaults. Empty for none.
  StringView registry_dwords;
  // RmGspFirmwareHeapSizeMB (8.5.1): 0 for the formula.
  uint32_t heap_override_mib = 0;
  // FWSEC in the VBIOS (Turing to Ada, integration request R2): the FWSEC section, the PC-AT image's length and BIT token 'p' +0.
  ConstByteView fwsec_section;
  uint64_t pcat_length = 0;
  uint32_t fwsec_table_pointer = 0;
  // Only this version (for a test of the other one, or a user's choice); empty: 570.144, then 535.113.01 where the chip has it (1.1).
  Optional<NvGspVersion> version;
  // The host's client (17.2): handle kClientHandleBase | index.
  uint32_t client_index = 1;
  StringView client_name = "theorycraft";
};

enum class NvGspDeviceStatus : uint8_t {
  Ok,
  BadArgument,    // a service missing from the configuration, or a call in the wrong state
  NotGspChip,     // BOOT_42 names no chip of 1.1 (or the device answers all-ones)
  Prepare,        // the GFW boot wait, the WPR2 check or the flush page (`prepare`)
  NoFirmware,     // no version has all its files (`firmware` names the first missing one of the preferred version)
  BadFirmware,    // a file is malformed (`firmware`, `firmware_error`)
  Layout,         // the VRAM is too small for the WPR2 layout (`layout`)
  NoFwsec,        // booter chips: the VBIOS FWSEC section is absent or does not decode (`fwsec`)
  OutOfMemory,
  Rpc,            // queueing the boot RPCs failed (`rpc`)
  Boot,           // the booter boot failed (`boot`, `booter_step`)
  Fsp,            // the FSP boot failed (`fsp`)
  PostInit,       // INIT_DONE, the static information or the interrupt table (`init`)
  BadReply,       // RM's FB regions do not give a usable VRAM layout below the non-WPR heap (9.4)
  Objects,        // the host's client, device or subdevice (`rm`)
};
[[nodiscard]] const char* nv_gsp_device_status_name(NvGspDeviceStatus status);

enum class NvGspDeviceState : uint8_t {
  Stopped,     // nothing allocated, the GPU untouched or brought back down
  Running,     // GSP-RM runs: rpc(), client() and the rest are valid
  Suspended,   // suspend() took GSP-RM down; resume() brings it back
  Failed,      // the GPU could not be brought down: it needs a reset; the memory GSP was given stays allocated
};

struct NvGspDeviceResult {
  NvGspDeviceStatus status = NvGspDeviceStatus::Ok;
  NvGspPrepareStatus prepare = NvGspPrepareStatus::Ok;
  NvGspFirmwareName firmware;                               // NoFirmware, BadFirmware
  NvGspFirmwareError firmware_error = NvGspFirmwareError::None;
  NvGspLayoutError layout = NvGspLayoutError::None;
  NvGspFwsecStatus fwsec = NvGspFwsecStatus::Ok;
  NvGspRpcStatus rpc = NvGspRpcStatus::Ok;
  NvGspBootResult boot;
  NvGspBooterStep booter_step = NvGspBooterStep::None;
  NvGspFspResult fsp;
  NvGspPostInitResult init;
  NvGspRmResult rm;
  NvGspPowerResult teardown;   // a failed boot: what bringing the GPU back down gave
  bool needs_reset = false;    // the GPU could not be brought down (the device is Failed)
  bool ok() const { return status == NvGspDeviceStatus::Ok; }
};

// --- the device

class NvGspDevice {
 public:
  explicit NvGspDevice(const NvGspDeviceConfig& config);
  NvGspDevice(const NvGspDevice&) = delete;
  NvGspDevice& operator=(const NvGspDevice&) = delete;
  ~NvGspDevice() { release_all(); }

  // Set before boot(); null drops the events (they are still counted by the router).
  void set_event_handler(INvGspDeviceEvents* handler) { handler_ = handler; }

  // 7.1 to 7.5 from Stopped. On success the device is Running. On failure: Stopped when the GPU was left quiet (or never touched), Failed
  // otherwise (needs_reset).
  [[nodiscard]] NvGspDeviceResult boot();
  // 15.1 from Running: the device client and its objects freed, GSP-RM unloaded, WPR2 down (booter chips) or the RISC-V core halted (FMC
  // chips), then every buffer released (Stopped). When the GPU could not be brought down the device is Failed. The family unit frees its
  // own display and channels first.
  [[nodiscard]] NvGspPowerResult unload();
  // 15.2 from Running. A failure before the unload message leaves the device Running (everything undone); a later one leaves it Suspended,
  // so that resume() or a GPU reset follows.
  [[nodiscard]] NvGspPowerResult suspend(INvGspPreservedMemory& preserved);
  // 15.3 from Suspended: Running again, or Failed.
  [[nodiscard]] NvGspPowerResult resume(INvGspPreservedMemory& preserved);

  // The GSP vector's routine, in the interrupt handler (14.1). Valid while Running; returns an empty result otherwise.
  [[nodiscard]] NvGspIrqResult service_interrupt();
  // The thread half: drains the message queue and dispatches events. NotInVersion when not Running.
  [[nodiscard]] NvGspRpcStatus drain();

  NvGspDeviceState state() const { return static_cast<NvGspDeviceState>(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }
  bool running() const { return state() == NvGspDeviceState::Running; }
  // Short text for the boot log ("running", "no firmware: nvidia/ga104/gsp/gsp-570.144.bin", ...). Static or kept in the device.
  const char* status_text() const { return status_text_; }

  // Valid after a successful boot (and while not Stopped).
  const NvGspChip& chip() const { return *chip_; }
  NvGspVersion version() const { return firmware_.version(); }
  NvGspRpc& rpc() { return *rpc_; }
  NvGspRmClient& client() { return *client_; }
  NvGspInternal internal() const { return NvGspInternal{info_.static_info.internal_client, info_.static_info.internal_subdevice}; }
  const NvGspPostInitInfo& info() const { return info_; }
  const NvGspWprLayout& layout() const { return layout_; }
  const NvGspVramLayout& vram() const { return vram_; }
  bool display_present() const { return fb_inputs_.display_present; }
  NvGspFalcon& gsp_falcon() { return *gsp_; }
  NvGspChannelTable& channels() { return channels_; }
  NvGspEventRouter& router() { return *router_; }
  // A log buffer (8.6): `put` non-zero proves GSP ran; the raw words go to NvGspLogReader.
  ConstByteView log(NvGspLog which) const { return libos_.allocated() ? libos_.log(which) : ConstByteView(); }
  // The WPR metadata as the host filled it (with the FMC offsets recorded on FMC chips).
  ConstByteView wpr_meta() const { return wpr_meta_.valid() ? wpr_meta_.view().first(kWprMetaBytes) : ConstByteView(); }
  const NvGspFirmwareSet& firmware() const { return firmware_; }
  uint64_t unrouted_notifications() const { return __atomic_load_n(&unrouted_, __ATOMIC_RELAXED); }

 private:
  // Routes the router's decoded events to the family unit (runs on the dispatching thread).
  class EventAdapter final : public INvGspEventHandler {
   public:
    explicit EventAdapter(NvGspDevice& device) : device_(device) {}
    void on_post_event(const NvGspPostEvent& event) override;
    void on_rc_triggered(const NvGspRcTriggered& rc) override;
    void on_mmu_fault_queued() override;
    void on_os_error(const NvGspOsErrorLog& log) override;

   private:
    NvGspDevice& device_;
  };

  [[nodiscard]] NvGspDeviceResult boot_steps();
  [[nodiscard]] NvGspDeviceResult load_firmware();
  [[nodiscard]] NvGspDeviceResult build_memory();
  [[nodiscard]] NvGspDeviceResult start_firmware();
  // After a boot failure: brings the GPU down as far as possible. Returns true when it is quiet.
  [[nodiscard]] bool recover(NvGspDeviceResult& result);
  NvGspPowerContext power_context();
  void release_all();
  void set_status(const NvGspDeviceResult& result);
  void set_state(NvGspDeviceState state) { __atomic_store_n(&state_, static_cast<uint8_t>(state), __ATOMIC_RELEASE); }

  driver::IRegisterSpace* bar0_;
  driver::ITimeSource* time_;
  allocators::IAllocator& allocator_;
  NvGspDeviceConfig config_;
  INvGspDeviceEvents* handler_ = nullptr;
  EventAdapter adapter_{*this};
  uint8_t state_ = static_cast<uint8_t>(NvGspDeviceState::Stopped);   // NvGspDeviceState, read by other threads (running())
  const char* status_text_ = "not started";
  char status_buffer_[96] = {};

  const NvGspChip* chip_ = nullptr;
  UniquePointer<NvGspFalcon> gsp_, sec2_;
  NvGspFirmwareSet firmware_;
  NvGspFbInputs fb_inputs_;
  NvGspWprLayout layout_;
  NvGspVramLayout vram_;
  NvGspFlushPage flush_page_;
  NvGspPagedMemory rm_image_;
  NvGspRadix3 radix3_;
  driver::DmaBuffer bootloader_copy_, signature_copy_, wpr_meta_;
  NvGspLibos libos_;
  NvGspQueue queue_;
  UniquePointer<NvGspRpc> rpc_;
  UniquePointer<NvGspEventRouter> router_;
  UniquePointer<NvGspRmClient> client_;
  NvGspFwsecDescriptor fwsec_;
  bool has_fwsec_ = false;
  NvGspFspBoot fsp_boot_;
  NvGspPostInitInfo info_;
  NvGspChannelTable channels_;
  NvGspSuspendResume suspend_resume_;
  uint32_t app_version_ = 0;
  // How far the boot got, for recover().
  bool firmware_started_ = false;   // FWSEC-FRTS, booter_load or the COT message ran: the GPU is no longer as the host found it
  bool rm_started_ = false;         // the RISC-V core reported active: GSP-RM runs and is unloaded on failure
  uint64_t unrouted_ = 0;
};

}  // namespace hardware::nv_gsp
