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

// One Navi 4x GPU (docs/Hardware/AMD/Navi4x.md section 18 steps 1 and 3; sections 1, 4, 7.1). start() does step 1 of the checklist:
//
//   1. the PCI function must answer (configuration space not all ones); memory decoding is switched on if the firmware left it off;
//   2. BAR 5 (registers), BAR 2 (doorbells) and BAR 0 (the video memory aperture) are sized and mapped (BAR 0 by its Resizable BAR
//      control when the function has one, otherwise by the standard sizing probe with memory decoding off around it);
//   3. a register BAR that reads all ones is refused;
//   4. the IP discovery table is located and read (amd_core::load_discovery: frame-buffer aperture first, then MM_INDEX);
//   5. the graphics core must be GC 12.0.0 or 12.0.1 (anything else is not this unit's);
//   6. every block's segment bases come from the table (a missing required block is named in status());
//   7. the facts of section 1 are read: silicon and external revision, product name, video memory size, the IP versions of the other
//      blocks, the firmware names' inputs, and the reset decision inputs of 7.1.
//
// What start() does not do yet: the reset of 7.1 (needs the SMU, FirmwarePspSmu), and steps 3-16 of section 18 (their register
// sequences exist in the other files of the unit; the PSP and SMU steps they need between them do not). Until then the instance is
// an identification probe (IGpuProbe) that leaves the device as the firmware set it up, apart from memory decoding, which stop() and
// a failed start() switch off again when start() switched it on.
//
// The temperature needs the SMU metrics table (section 15.7, FirmwarePspSmu): temperature_millicelsius() answers -1 ("unknown").
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscoveryLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePci.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi4x {

// Section 4 BARs.
inline constexpr uint8_t kFrameBufferBar = 0, kDoorbellBar = 2, kRegisterBar = 5;
// The register window mapped: at least 512 KiB (the HDP remap page of section 4 is its last 4 KiB page), at most 2 MiB; registers beyond
// it go through the RSMU pair (AmdNavi4xMmio).
inline constexpr uint64_t kRegisterWindowMinBytes = 0x80000, kRegisterWindowMaxBytes = 0x200000;
// The kernel doorbell page: every index of the section 4 table (up to 0x190, 8 bytes each) lies in the first 4 KiB of BAR 2.
inline constexpr uint64_t kKernelDoorbellBytes = 0x1000;
// The part of the video memory aperture mapped for the kernel (the GART table and the CPU's buffers live there). A larger BAR is used
// up to this size; the rest is reached by the GPU only.
inline constexpr uint64_t kApertureMapMaxBytes = 256ull << 20;

// The size of a memory BAR by the standard probe (all ones written with memory decoding off, the mask read back, everything restored).
// 0 for an I/O BAR, an unimplemented one, or a function that answers all ones. A 64-bit BAR is sized over both dwords.
[[nodiscard]] uint64_t pci_bar_bytes(const IPciBus& bus, PciAddress address, uint8_t bar);

// Why start() failed (status() gives the text).
enum class StartError : uint8_t {
  kNone,
  kServices,          // allocator, time or PCI bus missing
  kNotAmd,
  kGone,              // the configuration space reads all ones
  kDecode,            // memory decoding could not be switched on
  kNoRegisterBar,
  kRegisterBarSize,   // BAR 5 smaller than 512 KiB
  kMapRegisters,
  kNoDoorbellBar,
  kMapDoorbells,
  kNoFrameBufferBar,
  kMapAperture,
  kOutOfMemory,
  kAllOnes,           // the register BAR reads all ones
  kDiscovery,         // no usable IP discovery table
  kNoGc,              // the table lists no graphics core
  kNotNavi4x,         // a graphics core other than 12.0.0 / 12.0.1
  kMissingBlock,      // a required block has no bases (status names it)
  kVramNotReady,      // RCC_CONFIG_MEMSIZE reads 0 or all ones
};

// What start() read (section 1 and 7.1).
struct DeviceFacts {
  Chip chip = Chip::kNavi48;
  IpVersion gc, sdma, mp0, mp1, vcn, dcn, nbio, osssys, hdp, mmhub, smuio, lsdma;
  uint32_t sdma_engines = 0, vcn_instances = 0;
  uint8_t pci_revision = 0;
  uint8_t silicon_revision = 0;      // STRAP_ATI_REV_ID_DEV0_F0
  uint8_t external_revision = 0;     // + 0x40 / + 0x50
  const char* product = "AMD Unknown";
  uint64_t vram_bytes = 0;
  uint64_t aperture_bytes = 0;       // the whole of BAR 0
  uint64_t aperture_mapped = 0;      // the part mapped (min(BAR 0, kApertureMapMaxBytes))
  uint64_t doorbell_bus = 0;         // BAR 2's bus address (for the self-ring aperture, section 4)
  uint64_t doorbell_bar_bytes = 0;
  uint64_t register_window = 0;      // bytes of BAR 5 mapped
  bool sos_alive = false;            // 7.1: MPASP_SMN_C2PMSG_81 non-zero
  bool reset_needed = false;         // 7.1: a discrete card whose security OS is alive
  amd_core::GcInfo gc_info;          // the discovery GC table
  FirmwareTarget firmware;           // inputs of the firmware names (8.1)
};

class AmdNavi4xDevice final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit AmdNavi4xDevice(const driver::DriverBindContext& context);
  AmdNavi4xDevice(const AmdNavi4xDevice&) = delete;
  AmdNavi4xDevice& operator=(const AmdNavi4xDevice&) = delete;

  // --- IDriverInstance and IGpuProbe
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_.c_str(); }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;   // the probe enables no interrupt and keeps no device state
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  int32_t temperature_millicelsius() override { return -1; }   // unknown without the SMU (header comment)

  StartError error() const { return error_; }
  bool started() const { return started_; }
  const DeviceFacts& facts() const { return facts_; }
  const amd_core::DiscoveryTable* discovery() const { return table_ ? table_.get() : nullptr; }
  AmdNavi4xMmio* mmio() { return mmio_ ? mmio_.get() : nullptr; }
  amd_core::AmdCoreMmio* core_mmio() { return core_ ? core_.get() : nullptr; }
  driver::IRegisterSpace* doorbells() { return doorbells_; }
  driver::IRegisterSpace* aperture() { return aperture_; }
  // Section 17: the DEV_INFO state that identification alone determines (the topology and clocks come with the GFX and SMU bring-up).
  void device_state(amd_core::AmdInfoDeviceState& out) const;
  // The same with the harvesting of 7.6 read by the graphics bring-up: the compute-unit bitmap and count and the enabled render
  // backends (fill_cu_info).
  void device_state(amd_core::AmdInfoDeviceState& out, const Topology& topology) const;

 private:
  [[nodiscard]] bool fail(StartError error, const char* detail = nullptr);
  void release();
  [[nodiscard]] bool map_bars();
  [[nodiscard]] bool identify();
  [[nodiscard]] bool read_facts();

  driver::DriverBindContext context_;
  FixedString<64> name_;
  FixedString<64> status_;
  StartError error_ = StartError::kNone;
  bool started_ = false;
  bool decode_switched_on_ = false;
  driver::MmioRegisterSpace register_storage_, doorbell_storage_, aperture_storage_;
  driver::IRegisterSpace* registers_ = nullptr;
  driver::IRegisterSpace* doorbells_ = nullptr;
  driver::IRegisterSpace* aperture_ = nullptr;
  UniquePointer<amd_core::AmdCoreMmio> core_;
  UniquePointer<amd_core::DiscoveryTable> table_;
  UniquePointer<ByteBuffer> binary_;
  UniquePointer<AmdNavi4xMmio> mmio_;
  DeviceFacts facts_;
};

// Section 17 / 7.6: DEV_INFO's compute-unit bitmap ([4][4]: shader engine i, array j at [i % 4][j + (i / 4) * 2], each WGP two bits), the
// active compute-unit count and the enabled render-backend mask from the topology. Engines or arrays beyond the table are left out (a
// Navi 4x has 4 engines of 2 arrays). The always-on masks stay 0: Navi4x.md names no always-on compute units (see the status file).
void fill_cu_info(const Topology& topology, uint32_t shader_engines, uint32_t arrays_per_engine, amd_core::AmdInfoDeviceState& out);

// The factories of the two descriptions (AmdNavi4xRegistration.cpp): the named device ids, and any AMD display function the AmdgpuCore
// PCI table does not know (the class-wide pattern, index 3 of the patterns).
UniquePointer<driver::IDriverInstance> create_amd_navi4x(const driver::DriverBindContext& context);
UniquePointer<driver::IDriverInstance> create_amd_navi4x_by_class(const driver::DriverBindContext& context);
void register_amd_navi4x(driver::DriverRegistry& registry);

}  // namespace hardware::amd_navi4x
