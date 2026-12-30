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

// The engines of one GC 10.3 GPU (docs/Hardware/AMD/Navi2x.md 7.1, 15.1, 15.6, 15.7, 18): what AmdNavi2xDevice::start() runs once the chip
// is identified and its BARs are mapped. In order:
//   1. the PCI function: memory decoding and bus mastering on (AmdgpuCore.md 4.3);
//   2. the firmware unit's view of the chip (AmdNavi2xFwDevice: the segment bases of MP0, MP1, THM, SMUIO, ... from the discovery table);
//   3. the video BIOS (15.6, AtomBios.md 7.1: the VRAM copy when the chip is posted, the expansion ROM, the SMUIO ROM port) and its
//      firmware_info (BIOS scratch base, boot pptable ID);
//   4. 7.1 step 3: the post test (BIOS_SCRATCH_7 bit 9, AtomBios.md 7.4) and ASIC_Init v2.1 after the PSP bootloader is ready when it fails
//      (every GC 10.3 board is posted by its option ROM or the system firmware, so this runs only after a reset that lost the post);
//   5. the SMU's mailboxes (prepare_smu, 15.6);
//   6. 7.1 step 2: the reset before init of a discrete chip whose PSP already runs (15.1: mode 1 through the SMU, the PSP bootloader wait),
//      then ASIC_Init again (AtomBios.md 7.6 after a full reset);
//   7. the power-play table of a discrete chip (FirmwarePspSmu.md 7.3 step 6 / 8.8: the SMU firmware file's table or the VBIOS's);
//   8. the PSP (AmdNavi2xPspOwner), the graphics-core, SDMA and VCN / JPEG blocks, and the bring-up of AmdNavi2xBringUp (COMMON, GMC,
//      IH, PSP, SMU, GC, SDMA, VCN; 18 items 2 to 10; the GMC places the bus window the VCN rings need), then late init (gating of 15.3,
//      the reset magic).
// A failure at any step undoes the steps before it (step() names it; status() is the boot-log text), so nothing stays enabled or allocated.
//
// Before step 8 the size of the pre-OS frame buffer is read from the display registers (9.1, AmdNavi2xPreOsFramebuffer) and kept out of
// the GPU memory's allocators. The display block (12, 18 item 10: AmdNavi2xDisplayBlock over AmdNavi2xDisplayEngine and the VBIOS's
// command tables) is built on the discrete chips whose DCN is 3.0.0 (Navi 21 / 22) from the VBIOS's dce_info clocks and display paths;
// it is left out on the APUs (their display goes through the APU display mailbox, not written yet) and on DCN 3.0.2 / 3.0.3 until
// DisplayCore's register tables for them are fixed (status file, R13), so that the rest of those devices still starts. The VCN block is
// built when the identification found a VCN instance that is not harvested.
//
// Threads: start(), stop(), suspend() and resume() run one at a time (the device's start, stop and power transitions). The temperature may
// be read from any thread while running (the SMU's metrics lock).
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePci.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDisplayBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDisplayVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xFirmwareBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGcBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xInfoDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPreOsFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSdmaBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xVbios.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi2x {


struct EnginesConfig {
  const amd_core::DiscoveryTable* table = nullptr;
  PciAddress address{};
  driver::IFirmwareSource* firmware = nullptr;
  const driver::DriverServices* services = nullptr; // the VBIOS's expansion-ROM mapping
  uint64_t vram_bytes = 0;
  ByteView vram_cpu;                                // the CPU view of VRAM (BAR 0, or the carve-out of an APU)
  // 9.1: the pre-OS frame buffer is measured from the display registers; with `measure_preos` false `reserved_low` is kept instead.
  bool measure_preos = true;
  uint64_t reserved_low = 0;
  driver::IRegisterSpace* doorbells = nullptr;      // BAR 2
  uint64_t doorbell_bar_physical = 0;
  uint32_t compute_rings = kMaxComputeRings;
  bool removable = false;                           // an external enclosure: no ATRM (AtomBios.md 7.1.1)
  // The system firmware's version string (SMBIOS type 0 "BIOS Version"): 13's Steam Deck quirk turns the VCN's indirect SRAM off on
  // F7A0113 / F7A0114. Empty when unknown (DriverServices carries no SMBIOS yet: status file, R12), which keeps indirect SRAM on.
  StringView system_firmware_version;
  bool video = true;                                // build the VCN / JPEG block (when the chip has a VCN instance left)
  bool display = true;                              // build the display block (where the chip's display is supported, see above)
  bool seamless_boot = false;                       // the display keeps the firmware's mode (DisplayCore.md 7.2 step 8)
  // The identity INFO reports (17): the PCI device ID and revision, and STRAP_ATI_REV_ID (1.2).
  uint16_t device_id = 0;
  uint8_t pci_revision = 0;
  uint32_t strap_revision = 0;
};

enum class EnginesStep : uint8_t {
  kNone,
  kBadConfig,       // a missing service, or a discovery table without the GC record (7.5)
  kPci,             // memory decoding / bus mastering did not switch on
  kFwBases,         // MP0 or MP1 has no segment 0 in the table
  kVbios,           // no video BIOS, or not atomfirmware (vbios_status())
  kPost,            // the post test or ASIC_Init failed (atom_error())
  kSmuSetup,        // the SMU's back end or mailbox (smu_setup_status())
  kReset,           // the reset before init (reset_status())
  kSmuFirmware,     // the SMU firmware file (for the power-play table) is missing
  kPowerPlay,       // the power-play table (power_play_error())
  kOutOfMemory,
  kBringUp,         // AmdNavi2xBringUp::init (bring_up().error() and the blocks' own status)
  kLateInit,
  kNotRunning,      // suspend / resume while not running
  kSuspend,
  kResume,
  kInfo,            // the INFO facts could not be built or attached (info_status())
  kPreOsFb,         // the display registers of the pre-OS frame buffer could not be read (preos_status())
  kDisplay,         // the VBIOS's display clocks or paths were refused, or the display identity (display_atom_error(), display_status())
};
const char* engines_step_name(EnginesStep step);

class AmdNavi2xEngines final : private IFirmwareVersionSink, private IResetPlatform, private amd_atom::IAmdAtomHost {
 public:
  // `mmio` the register BAR, `id` the identification (with its ChipInfo), `allocator` for objects and DMA memory (GTT pages); all outlive
  // the engines, and so do the configuration's pointers.
  AmdNavi2xEngines(amd_core::AmdCoreMmio& mmio, const Navi2xIdentity& id, const IPciBus& pci, allocators::IAllocator& allocator,
                   driver::ITimeSource& time, const EnginesConfig& config);
  AmdNavi2xEngines(const AmdNavi2xEngines&) = delete;
  AmdNavi2xEngines& operator=(const AmdNavi2xEngines&) = delete;
  ~AmdNavi2xEngines() { stop(); }

  [[nodiscard]] bool start();
  // The teardown of everything start() reached; safe to call more than once.
  void stop();
  // S3 (or S0ix on an APU): the bring-up's suspend (15.7).
  [[nodiscard]] bool suspend(bool s0ix);
  // The post test again (S3 may have lost it), then the bring-up's resume.
  [[nodiscard]] bool resume(bool s0ix);

  bool running() const { return running_; }
  bool suspended() const { return suspended_; }
  EnginesStep step() const { return step_; }
  // The boot-log text for the last failure ("running" when none).
  const char* status() const;
  // The edge temperature from the SMU's metrics while the PMFW runs, else -1 (IGpuProbe's unknown).
  int32_t temperature_millicelsius();
  // 17: the render node's INFO device, attached while the engines run (not while suspended or stopped).
  AmdNavi2xInfoDevice& info() { return info_; }
  InfoStatus info_status() const { return info_status_; }
  InfoAttachStatus info_attach_status() const { return info_attach_; }
  // VRAM_LOST_COUNTER (15.4): resumes after which the reset magic in the GART table had changed.
  uint32_t vram_lost() const { return vram_lost_; }

  AmdNavi2xBringUp& bring_up() { return up_; }
  AmdNavi2xSmu* smu() { return smu_ ? smu_.get() : nullptr; }
  IAmdNavi2xPspOwner* psp() { return psp_ ? psp_.get() : nullptr; }
  AmdNavi2xGcBlock* gc() { return gc_ ? gc_.get() : nullptr; }
  AmdNavi2xSdmaBlock* sdma() { return sdma_ ? sdma_.get() : nullptr; }
  AmdNavi2xVcnBlock* vcn() { return vcn_ ? vcn_.get() : nullptr; }
  AmdNavi2xDisplayBlock* display() { return display_ ? display_.get() : nullptr; }
  amd_atom::AtomError display_atom_error() const { return display_atom_error_; }
  amd_display::AmdDisplayStatus display_status() const { return display_status_; }
  const AmdNavi2xVbios& vbios() const { return vbios_; }
  const AmdNavi2xPowerPlay& power_play() const { return power_play_; }
  AmdNavi2xFwDevice& fw_device() { return fw_; }
  VbiosStatus vbios_status() const { return vbios_status_; }
  amd_atom::AtomError atom_error() const { return atom_error_; }
  SmuSetupStatus smu_setup_status() const { return smu_setup_; }
  PreOsFbStatus preos_status() const { return preos_status_; }
  const PreOsFbReport& preos_framebuffer() const { return preos_; }
  Navi2xResetStatus reset_status() const { return reset_status_; }
  PowerPlayError power_play_error() const { return power_play_error_; }
  // What start() did on the way: a reset before init, and ASIC_Init runs (start and resume).
  bool reset_before_init() const { return reset_before_init_; }
  uint32_t posts() const { return posts_; }

 private:
  // --- IFirmwareVersionSink: the PSP read the files (software init, before any hardware init).
  void firmware_read(const PspFileVersions& versions) override;
  // --- IResetPlatform (15.1)
  void set_engine_hung_flag(bool hung) override;
  [[nodiscard]] bool save_pci_config() override { return pci_.save_config(); }
  [[nodiscard]] bool restore_pci_config() override { return pci_.restore_config() == amd_core::PciStatus::kOk; }
  void set_bus_master(bool enabled) override { (void)pci_.set_bus_master(enabled); }
  // No function-level reset service exists for a unit; the PCI method is only reached when forced, which the device never does.
  [[nodiscard]] bool pci_function_reset() override { return false; }
  // --- IAmdAtomHost: registers through the BAR; no PLL or MC space on amdgpu (AtomBios.md 6.1); configuration space through the bus.
  uint32_t read_register(uint32_t index) override { return mmio_.read(index); }
  void write_register(uint32_t index, uint32_t value) override { mmio_.write(index, value); }
  bool read_pll(uint8_t, uint32_t* value) override { *value = 0; return false; }
  bool write_pll(uint8_t, uint32_t) override { return false; }
  bool read_mc(uint8_t, uint32_t* value) override { *value = 0; return false; }
  bool write_mc(uint8_t, uint32_t) override { return false; }
  bool read_config(uint32_t offset, uint8_t bytes, uint32_t* value) override;
  bool write_config(uint32_t offset, uint8_t bytes, uint32_t value) override;

  // The live half of INFO over the running engines.
  class InfoHost final : public IInfoDeviceHost {
   public:
    explicit InfoHost(AmdNavi2xEngines& engines) : e_(engines) {}
    [[nodiscard]] Optional<uint64_t> timestamp() override;
    uint32_t ready_rings(uint32_t hw_ip) override;
    amd_core::AmdInfoMemory memory() override;
    uint32_t vram_lost() override { return e_.vram_lost_; }
    uint32_t read_register(uint32_t dword) override { return e_.mmio_.read(dword); }
    [[nodiscard]] bool hold_gfxoff(bool hold) override;
    [[nodiscard]] amd_fw::SmuStatus read_metrics(ByteView out, uint32_t* bytes, amd_fw::MetricsLayout* layout) override;
    [[nodiscard]] Optional<uint32_t> svi_telemetry() override;

   private:
    AmdNavi2xEngines& e_;
  };

  amd_atom::IAmdAtomHost& atom_host() { return *this; }
  // 17: the facts of the running engines, then the attachment (after late init and after every resume).
  [[nodiscard]] bool attach_info();
  [[nodiscard]] bool fail(EnginesStep step);
  [[nodiscard]] bool read_vbios();
  // 7.1 step 3: the post test and ASIC_Init when it fails (or always, after a reset).
  [[nodiscard]] bool post(bool after_reset);
  [[nodiscard]] bool reset_if_needed();
  [[nodiscard]] bool build_power_play();
  [[nodiscard]] bool build_blocks();
  // The display block when the chip has a supported display; false: kDisplay or kOutOfMemory in step_.
  [[nodiscard]] bool build_display();
  // The AtomBios interpreter over the VBIOS (made once; ASIC_Init and the display's command tables share it).
  [[nodiscard]] bool ensure_interpreter();
  PspFirmwareRequest psp_request() const;

  amd_core::AmdCoreMmio& mmio_;
  const Navi2xIdentity& id_;
  const IPciBus& bus_;
  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  EnginesConfig config_;
  amd_core::AmdCorePciFunction pci_;
  AmdNavi2xGfx gfx_;
  AmdNavi2xBringUp up_;
  AmdNavi2xFwDevice fw_;
  AmdNavi2xVbios vbios_;
  AmdNavi2xPowerPlay power_play_;
  UniquePointer<amd_atom::AmdAtomInterpreter> atom_;
  amd_atom::AtomScratchPlan scratch_;
  PspFileVersions file_versions_;   // what the PSP's software init read (FW_VERSION of 17)
  UniquePointer<AmdNavi2xSmu> smu_;
  UniquePointer<IAmdNavi2xPspOwner> psp_;
  UniquePointer<AmdNavi2xGcBlock> gc_;
  UniquePointer<AmdNavi2xSdmaBlock> sdma_;
  UniquePointer<AmdNavi2xVcnBlock> vcn_;
  DisplayIdentity display_identity_;
  UniquePointer<AmdNavi2xDisplayVbios> display_vbios_;
  UniquePointer<AmdNavi2xDisplayEngine> display_engine_;
  UniquePointer<AmdNavi2xDisplayBlock> display_;
  amd_atom::AtomError display_atom_error_ = amd_atom::AtomError::None;
  amd_display::AmdDisplayStatus display_status_ = amd_display::AmdDisplayStatus::Ok;
  AmdNavi2xInfoDevice info_;
  InfoHost info_host_{*this};
  InfoStatus info_status_ = InfoStatus::kOk;
  InfoAttachStatus info_attach_ = InfoAttachStatus::kOk;
  uint32_t vram_lost_ = 0;
  EnginesStep step_ = EnginesStep::kNone;
  VbiosStatus vbios_status_ = VbiosStatus::kOk;
  amd_atom::AtomError atom_error_ = amd_atom::AtomError::None;
  SmuSetupStatus smu_setup_ = SmuSetupStatus::kOk;
  PreOsFbStatus preos_status_ = PreOsFbStatus::kOk;
  PreOsFbReport preos_;
  Navi2xResetStatus reset_status_ = Navi2xResetStatus::kOk;
  PowerPlayError power_play_error_ = PowerPlayError::kNone;
  uint32_t saved_command_ = 0;   // the command half of the PCI command dword before start() (restored when start() fails)
  bool command_saved_ = false;
  FixedString<96> status_text_;
  bool running_ = false;
  bool suspended_ = false;
  bool reset_before_init_ = false;
  uint32_t posts_ = 0;
};

}  // namespace hardware::amd_navi2x
