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

// One GC 11 GPU (N1): the driver instance the registry builds for a PCI function (AmdNavi3xRegistration.cpp). start() does step 1 of
// Navi3x.md section 18 and the bus resources of section 4 (A7):
//
//   1. the function must answer; memory decoding and bus mastering are switched on (and off again by stop() or a failed start() when
//      start() switched them on);
//   2. BAR 5 (registers, at least 512 KiB), BAR 2 (doorbells) and BAR 0 are sized by the standard probe and the register and doorbell
//      windows mapped (driver_register_space);
//   3. the IP discovery table is located and read (amd_core::load_discovery: the frame-buffer aperture is not mapped yet, so MM_INDEX);
//   4. the GC version must be one of this document (chip_info), otherwise start() fails and the host offers the function to the next unit;
//   5. the facts of section 1 / 4 are read: the NBIO model, STRAP0 (silicon and external revision), the product name, the DCN model, the
//      VRAM size (RCC_CONFIG_MEMSIZE);
//   6. on a discrete chip BAR 0 is grown to cover VRAM (Resizable BAR, `rebar` option); on an APU the carve-out address is read from the
//      MMHUB (GCMC_VM_FB_OFFSET << 24); the CPU's VRAM window is mapped up to kApertureMapMaxBytes.
//
//   7. the video BIOS (AmdNavi3xVbios: the VRAM copy, the expansion ROM BAR, the SMUIO ROM port), its BIOS scratch base and board table;
//      no image is not a failure (facts().vbios says why); then the reset host (AmdNavi3xResetHost) and the POST (AmdNavi3xPost) over it;
//   8. on a discrete chip, 7.2 step 6: whether the PSP bootloader has already run (MP0_SMN_C2PMSG_81), i.e. the chip needs a reset before
//      the driver's init (facts().reset_needed);
//   9. with InstanceOptions::bring_up, the POST of a GPU the boot firmware did not post (AmdgpuCore.md 7.5 rule 5), then the device
//      bring-up of AmdNavi3xBringUp (COMMON, GMC, IH, PSP, SMU, GC, SDMA, MES) over the CPU's byte view of the VRAM window (vram_cpu()),
//      with the reset host and the POST for the 7.2 step 6 reset. A missing firmware file fails start() cleanly (contract 12);
//  10. with the bring-up running, the render node's INFO answers (info(): AmdNavi3xInfoDevice over AmdNavi3xInfoHost, Navi3x.md 17.1):
//      attached at the end of start() and resume(), detached before stop(), suspend() and a failed start. Without the bring-up info()
//      answers as a device without running engines (runtime_resume: ENODEV).
//
// bring_up is off by default for now: no display, recovery ladder or user-space interface sits on top of it yet (status file N1b-2), and
// the VRAM the boot firmware still scans out of is not known to the instance (reserved_vram_bytes must cover it, 9.2 step 4), so turning
// it on by default could overwrite the boot framebuffer. Without it the instance offers probe() only and leaves the GC as the firmware set
// it up. The temperature needs the SMU metrics table: temperature_millicelsius() answers -1 ("unknown").
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscoveryLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePci.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xBars.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInfoDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInfoHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xResetHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi3x {

// The register window mapped: the whole BAR 5 up to 2 MiB (registers beyond it go through the PCIE pair, AmdCoreMmio).
inline constexpr uint64_t kRegisterWindowMaxBytes = 0x200000;
// The kernel's share of the VRAM window (the rest is reached by the GPU only).
inline constexpr uint64_t kApertureMapMaxBytes = 256ull << 20;

enum class StartError : uint8_t {
  kNone,
  kServices,       // allocator, time or PCI bus missing
  kNotPci,
  kGone,           // the configuration space reads all-ones
  kEnable,         // memory decoding or bus mastering could not be switched on
  kBars,           // a BAR is missing, of the wrong kind or too small
  kMapRegisters,
  kMapDoorbells,
  kOutOfMemory,
  kAllOnes,        // the register BAR reads all-ones
  kDiscovery,      // no usable IP discovery table
  kNotNavi3x,      // the GC is not one of this document's versions
  kNoNbio,         // the discovery table lacks the NBIO block, or its model is not one of 1.1
  kVram,           // no VRAM size, or no CPU window onto it
  kMapAperture,
  kBringUp,        // the device bring-up failed (bring_up() says where), or it cannot run (no CPU view of VRAM, no firmware source)
};
const char* start_error_name(StartError error);

struct DeviceFacts {
  const ChipInfo* chip = nullptr;
  amd_core::IpVersion gc, nbio, mmhub, mp0, mp1, dcn;
  NbioModel nbio_model = NbioModel::kUnknown;
  DcnModel dcn_model = DcnModel::kUnknown;
  uint8_t pci_revision = 0;
  bool strap_read = false;            // STRAP0 had an index for this NBIO model
  uint8_t silicon_revision = 0;
  uint8_t external_revision = 0;
  const char* product = "AMD Radeon (GC 11)";
  uint64_t vram_bytes = 0;
  GpuBars bars;
  bool aperture_resized = false;
  amd_core::PciStatus resize_status = amd_core::PciStatus::kOk;
  VramWindow window;
  uint64_t aperture_mapped = 0;
  bool reset_checked = false;         // 7.2 step 6 was answered (discrete chips)
  bool reset_needed = false;          // the PSP bootloader has run: a reset before init
  // The video BIOS (AmdNavi3xVbios): where it came from, or why there is none. Not having one does not fail start(): the SMU then uses
  // the PMFW's own board table and the reset writes no engine-hung flag.
  VbiosError vbios = VbiosError::kNoImage;
  amd_atom::AtomSource vbios_source = amd_atom::AtomSource::Atrm;
  uint32_t vbios_bytes = 0;
  uint32_t bios_scratch_base = 0;
  bool vbios_needs_post = false;      // BIOS_SCRATCH_7 says the GPU was not posted (AtomBios.md 7.4)
  PostStatus post = PostStatus::kNotRun;   // the POST of start() with the bring-up (AmdgpuCore.md 7.5 rule 5)
};

struct InstanceOptions {
  bool rebar = true;          // grow BAR 0 to cover VRAM (AmdgpuCore 4.1)
  bool passthrough = false;   // an APU passed through to a guest: VRAM through BAR 0
  bool bring_up = false;      // run AmdNavi3xBringUp in start() (see the header comment for why it is off by default)
  uint64_t reserved_vram_bytes = 0;   // VRAM from offset 0 the boot firmware still uses (scan-out), kept out of the kernel's use
  bool vbios = true;          // fetch the video BIOS in start() (AmdNavi3xVbios)
};

class AmdNavi3xInstance final : public driver::IDriverInstance, public IGpuProbe, private IIhBusMaster {
 public:
  explicit AmdNavi3xInstance(const driver::DriverBindContext& context, const InstanceOptions& options = InstanceOptions());
  AmdNavi3xInstance(const AmdNavi3xInstance&) = delete;
  AmdNavi3xInstance& operator=(const AmdNavi3xInstance&) = delete;

  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_.c_str(); }
  [[nodiscard]] bool start() override;
  void stop() override;
  // The probe keeps no state in the device: suspend saves the configuration space, resume restores it (15.3) and checks that the
  // function still answers with the same GC.
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }

  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  int32_t temperature_millicelsius() override { return -1; }

  StartError error() const { return error_; }
  bool started() const { return started_; }
  const DeviceFacts& facts() const { return facts_; }
  const amd_core::DiscoveryTable* discovery() const { return table_ ? table_.get() : nullptr; }
  driver::IRegisterSpace* registers() { return registers_; }
  driver::IRegisterSpace* doorbells() { return doorbells_; }
  driver::IRegisterSpace* aperture() { return aperture_; }
  // The CPU's bytes of the VRAM window (empty when the window was lent by the host as a register space, which has no byte view).
  ByteView vram_cpu() const { return vram_cpu_; }
  AmdNavi3xBringUp* bring_up() { return bring_up_.get(); }
  const AmdNavi3xVbios* vbios() const { return vbios_ && vbios_->present() ? vbios_.get() : nullptr; }
  // The IResetHost handed to the bring-up (7.2 step 6) and to later resets; null before start() or on an APU.
  AmdNavi3xResetHost* reset_host() { return reset_host_.get(); }
  // The POST over the video BIOS (AmdgpuCore.md 7.5), handed to the bring-up for its reset; null before start().
  AmdNavi3xPost* post() { return post_.get(); }
  // The INFO answers of the render node (attached while the bring-up runs).
  AmdNavi3xInfoDevice& info() { return info_; }
  // Resumes after which the GART table's reset magic was gone (VRAM lost, 15.4).
  uint32_t vram_lost_count() const { return vram_lost_; }

 private:
  [[nodiscard]] bool fail(StartError error, const char* detail = nullptr);
  void release();
  [[nodiscard]] bool enable_function();
  [[nodiscard]] bool map_windows();
  [[nodiscard]] bool identify();
  [[nodiscard]] bool read_facts();
  [[nodiscard]] bool map_vram();
  void check_reset();
  [[nodiscard]] bool fetch_vbios();
  [[nodiscard]] bool make_reset_host();
  [[nodiscard]] bool start_bring_up();
  [[nodiscard]] bool attach_info();
  void detach_info();
  [[nodiscard]] bool enable_bus_mastering() override;   // IIhBusMaster (14.3)

  driver::DriverBindContext context_;
  InstanceOptions options_;
  FixedString<64> name_;
  FixedString<160> status_;
  StartError error_ = StartError::kNone;
  bool started_ = false;
  bool decode_switched_on_ = false, master_switched_on_ = false;
  driver::MmioRegisterSpace register_storage_, doorbell_storage_, aperture_storage_;
  driver::IRegisterSpace* registers_ = nullptr;
  driver::IRegisterSpace* doorbells_ = nullptr;
  driver::IRegisterSpace* aperture_ = nullptr;
  UniquePointer<amd_core::AmdCorePciFunction> function_;
  UniquePointer<amd_core::AmdCoreMmio> core_;
  UniquePointer<amd_core::DiscoveryTable> table_;
  UniquePointer<ByteBuffer> binary_;
  DeviceFacts facts_;
  ByteView vram_cpu_;
  UniquePointer<AmdNavi3xVbios> vbios_;
  UniquePointer<AmdNavi3xResetHost> reset_host_;
  UniquePointer<AmdNavi3xPost> post_;
  UniquePointer<AmdNavi3xBringUp> bring_up_;
  UniquePointer<AmdNavi3xInfoHost> info_host_;
  AmdNavi3xInfoDevice info_;
  uint32_t vram_lost_ = 0;
};

UniquePointer<driver::IDriverInstance> create_amd_navi3x(const driver::DriverBindContext& context);
void register_amd_navi3x(driver::DriverRegistry& registry);

}  // namespace hardware::amd_navi3x
