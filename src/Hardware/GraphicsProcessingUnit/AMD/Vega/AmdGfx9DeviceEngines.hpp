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

// What the device gives the engine bring-up (docs/Hardware/AMD/Vega.md 18 step 6 and the platform hooks of 7.2 and 14.2):
//   - memory: GTT buffers (AmdGfx9Gtt; the shared layer gives no CPU view of VRAM, integration request R3);
//   - the microcode: the files of 8.1 read through the firmware source, parsed and placed (AmdGfx9PspLoad), then the PSP started and
//     every image loaded in the order of 8.2 through FirmwarePspSmu (AmdFwPsp, AmdFwPspLoader, FirmwarePspSmu.md 7.2); on a resume
//     the same images go through the loader again; on a suspend or unload the loader's suspend (TAs, TMR, KM ring);
//   - the GMC hooks of 7.2 step 5: the legacy VGA release (release_legacy_vga of AmdGfx9PreOs, decision D43), the MMHUB power-gating
//     request through the APU SMU (AmdGfx9ApuSmu, Raven and Raven2), the UMC counter initialisation of 9.8 (AmdGfx9UmcRas::init,
//     Vega 20, Arcturus; Aldebaran never gets here, G-MMHUB17);
//   - the APU SMU for the bring-up: the SDMA power requests of 13.1.2 (sdma_power()) and the GFXOFF control of 15.5 (gfxoff()), with
//     the GFXOFF rules applied once the images are known (gfxoff_setup: the 15.5 board quirks, the 8.3 RLC rule with the Raven kicker,
//     the Raven 1 SMU firmware rule of FirmwarePspSmu.md 7.6 step 4); on the Raven family the SMU firmware version (GetSmuVersion) is
//     read before the files, since it chooses the kicker RLC image (8.1);
//   - the IH hooks: bus mastering through the PCI command register (14.2 step 6); the PSP register write of a VF is refused (this
//     driver binds bare-metal functions only).
// The PSP's load hooks: memory training is not asked on GFX9 (no GDDR6, PspLoadContext), PrepareMp1ForUnload is refused (no SMU
// messages from here), a TA's own initialisation (RAS, XGMI) is refused so the loader unloads that TA (FirmwarePspSmu.md 7.2 step 13).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPspLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9BringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9FwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9PreOs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9PspLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Smu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9UmcRas.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_gfx9 {

// The GC maxima for the bring-up (BringUpParams::gc_config). The gpu_info.bin layout is not in the documents (G-GPUINFO), so: the
// shader engines and the RBs per engine from GB_ADDR_CONFIG (5.3), one SH per SE (1.4: GFX9 has one shader array per engine), 16 CUs
// per SH (the 11.8 maximum; the CU discovery reads the real ones from CC/GC_USER_SHADER_ARRAY_CONFIG). Renoir and Green Sardine take
// the discovery table's GC info where it has one.
GcConfig gc_config_for(Chip chip, uint32_t gb_addr_config, const amd_core::GcInfo* discovery_gc);

// Why the microcode was not loaded (AmdGfx9DeviceEngines::microcode_error).
enum class MicrocodeError : uint8_t {
  kNone,
  kNoFirmwareSource,   // the platform gives no firmware files
  kNoPsp,              // a chip whose PSP FirmwarePspSmu does not know (psp_supported)
  kMissingFile,        // a file of 8.1 the chip needs is not installed (missing_file names it)
  kBadFile,            // a file that does not parse
  kNoMemory,           // no buffer for the firmware images
  kPspInit,            // AmdFwPsp::init failed
  kPspLoad,            // the loader stopped (psp_report().failed_step)
  kSmuVersion,         // the Raven-family SMU did not answer GetSmuVersion (the RLC image cannot be chosen, 8.1)
};

// FirmwarePspSmu.md 7.6 step 4: the Raven SMU firmware version is GetSmuVersion >> 8; Raven 1 keeps GFXOFF off below 0x1E45.
inline constexpr uint32_t kRavenGfxoffMinSmuFirmware = 0x1E45;
constexpr uint32_t raven_smu_firmware(uint32_t raw) { return raw >> 8; }
// 15.5 / 8.3 / FirmwarePspSmu.md 7.6 step 4: whether the RLC and SMU firmware allow GFXOFF (the board quirks are the SMU control's).
bool gfxoff_firmware_ok(const Identity& identity, const CpVersions& versions, uint32_t smu_firmware);
const char* microcode_error_name(MicrocodeError error);

class AmdGfx9DeviceEngines final : public IAmdGfx9BringUpPlatform,
                                   public IGmcPlatform,
                                   public IAmdGfx9IhPlatform,
                                   public amd_fw::IPspLoadHooks,
                                   public IResetFirmware {
 public:
  // `gc` gives the GFXOFF status poll of 15.5 to the APU SMU; `external_revision` (1.2) identifies the display for the VGA release.
  AmdGfx9DeviceEngines(allocators::IAllocator& allocator, driver::ITimeSource& time, AmdGfx9Gtt& gtt, AmdGfx9FwDevice& fw, AmdGfx9Gc& gc,
                       driver::IFirmwareSource* firmware, const IPciBus* pci, PciAddress pci_address, const Identity& identity,
                       uint32_t external_revision);
  AmdGfx9DeviceEngines(const AmdGfx9DeviceEngines&) = delete;
  AmdGfx9DeviceEngines& operator=(const AmdGfx9DeviceEngines&) = delete;
  ~AmdGfx9DeviceEngines();

  // --- IAmdGfx9BringUpPlatform
  [[nodiscard]] bool allocate(uint64_t bytes, uint64_t alignment, BringUpBuffer* out) override;
  void release(BringUpBuffer& buffer) override;
  [[nodiscard]] bool load_microcode(bool resume, MicrocodeState* out) override;
  void unload_microcode(bool suspend) override;
  IGmcPlatform& gmc_platform() override { return *this; }
  IAmdGfx9IhPlatform& ih_platform() override { return *this; }
  GfxoffSetup gfxoff_setup(const MicrocodeState& microcode) override;

  // --- IGmcPlatform
  [[nodiscard]] bool release_legacy_vga() override;
  [[nodiscard]] bool request_mmhub_power_gating() override;
  [[nodiscard]] bool umc_init() override;
  // --- IAmdGfx9IhPlatform
  [[nodiscard]] bool enable_bus_mastering() override;
  [[nodiscard]] bool psp_program_register(uint32_t register_id, uint32_t value) override;
  // --- IPspLoadHooks
  [[nodiscard]] amd_fw::PspStatus train_memory() override;
  [[nodiscard]] bool prepare_mp1_for_unload() override;
  [[nodiscard]] bool ta_started(amd_fw::TaImage ta, uint32_t session, const amd_fw::GpuBuffer& shared) override;

  // --- IResetFirmware (15.6, FirmwarePspSmu.md 15.9): the PSP mode 1 (false when no PSP was started: the engines never ran, or the
  // unit was unloaded) and the APU SMU mode 2 (false on a discrete chip).
  [[nodiscard]] bool psp_mode1_reset() override;
  [[nodiscard]] bool smu_mode2_reset() override;
  // The next microcode loads belong to a reset's recovery (AmdgpuCore.md 15.4 step 6): the loader runs with `in_reset` and not as a
  // resume (FirmwarePspSmu.md 7.2: the reservation query is skipped, the RAS rule of the SMU load applies).
  void set_in_reset(bool in_reset) { in_reset_ = in_reset; }

  // What keeps the bring-up from completing on this chip before it writes anything (a hook above that must refuse), or nullptr. The
  // device does not start a bring-up that would stop half-way with the pre-OS display still scanning out of VRAM.
  const char* blocker();

  // The APU SMU's controls (null on a discrete chip, or when its mailbox cannot be addressed).
  ISdmaPowerControl* sdma_power() { return apu_smu_ready() ? &apu_smu_ : nullptr; }
  IGfxoffControl* gfxoff() { return apu_smu_ready() ? &apu_smu_ : nullptr; }
  AmdGfx9ApuSmu& apu_smu() { return apu_smu_; }
  AmdGfx9UmcRas& umc_ras() { return umc_ras_; }
  VgaReleaseStatus vga_status() const { return vga_status_; }

  MicrocodeError microcode_error() const { return error_; }
  Firmware missing_file() const { return missing_; }
  const amd_fw::PspLoadReport& psp_report() const { return report_; }
  bool psp_loaded() const { return loaded_; }
  // The SMU firmware version read on the Raven family (GetSmuVersion >> 8); 0 before it was read or on the other chips.
  uint32_t smu_firmware() const { return smu_firmware_; }

 private:
  static constexpr uint32_t kFiles = 13;   // pfp me ce mec mec2 rlc sdma0 sdma1 smc cap sos asd ta
  [[nodiscard]] bool read_smu_version();
  [[nodiscard]] bool read_files();
  [[nodiscard]] bool prepare();
  void drop_psp();
  bool apu_smu_ready() { return apu_smu_status_ == ApuSmuStatus::kOk; }

  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  AmdGfx9Gtt& gtt_;
  AmdGfx9FwDevice& fw_;
  driver::IFirmwareSource* firmware_;
  const IPciBus* pci_;
  PciAddress pci_address_;
  Identity identity_;
  uint32_t external_revision_;
  AmdGfx9ApuSmu apu_smu_;
  ApuSmuStatus apu_smu_status_ = ApuSmuStatus::kNotApu;
  AmdGfx9UmcRas umc_ras_;
  VgaReleaseStatus vga_status_ = VgaReleaseStatus::kNoDisplay;
  MicrocodeError error_ = MicrocodeError::kNone;
  Firmware missing_ = Firmware::kPfp;
  bool prepared_ = false;
  bool loaded_ = false;
  bool smu_version_read_ = false;
  bool in_reset_ = false;
  uint32_t smu_firmware_ = 0;
  ByteBuffer files_[kFiles];
  Gfx9Firmware parsed_;
  amd_fw::PspContainer sos_;
  amd_fw::TaContainer ta_;
  bool has_sos_ = false, has_ta_ = false;
  ConstByteView asd_;
  PspPlan plan_;
  amd_fw::GpuBuffer image_buffer_;
  amd_fw::PspUcode ucodes_[kMaxPspImages];
  UniquePointer<amd_fw::AmdFwPsp> psp_;
  UniquePointer<amd_fw::AmdFwPspLoader> loader_;
  amd_fw::PspLoadReport report_;
  // The bring-up's buffers are carved from one GTT block (the bring-up takes some 60 buffers on Arcturus, more than the GTT's slots):
  // a bump allocator over kArenaBytes, given back to the GTT when its last piece is released. BringUpBuffer::handle counts the pieces.
  static constexpr uint64_t kArenaBytes = 4ull << 20;
  GttBuffer arena_;
  uint64_t arena_used_ = 0;
  uint32_t arena_pieces_ = 0;
  uint32_t next_handle_ = 0;
};

}  // namespace hardware::amd_gfx9
