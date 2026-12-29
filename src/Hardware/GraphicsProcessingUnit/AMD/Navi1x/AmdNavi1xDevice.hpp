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

// One Navi 1x GPU (docs/Hardware/AMD/Navi1x.md), bound by the driver registry (AmdNavi1xRegistration.cpp) and started through the
// IDriverInstance contract (DriverArchitecture.md). start() runs the 7.1 sequence as far as this unit drives it:
//
//   1. the services and the chip of the PCI device (1.1), the PCI revision (config dword 0x08);
//   2. the register BAR (BAR 5, 512 KiB) mapped, the doorbell BAR (BAR 2) and the CPU-visible part of VRAM (BAR 0, its size found by the
//      standard PCI BAR sizing with memory decode off) mapped write-combined;
//   3. the chip answering (RCC_CONFIG_MEMSIZE not all-ones);
//   4. the IP layout (7.1 step 1): the discovery table, or the fixed layout on a Cyan Skillfish without one;
//   5. the reset check of 15.1 (C2PMSG_81): a chip whose PSP already runs is not started (the reset paths need the PSP and SMU this
//      sequence does not drive yet: an open gap of the status file);
//   6. every firmware image the chip and its load path need (section 8), read and parsed before the device is touched further: a missing
//      file fails start() with "no firmware: <name>" (ordinary before the system volume is mounted; the host retries);
//   7. NBIO (7.2): hardware_init, then the doorbell aperture (late_init) at the doorbell BAR;
//   8. the memory controller (9.1 to 9.3): the MC windows, the GART table, the scratch and dummy pages (AmdNavi1xMemory), both hubs and
//      the HDP (AmdNavi1xGmc::enable); GART changes flush the VMID 0 TLB of both hubs from then on.
//
// What follows in 7.1 (IH, PSP firmware load, SMU, GFX, SDMA, VCN) is not run yet: status() then reads "memory controller up; engines not
// started", and the device offers the identification probe (IGpuProbe) only. Nothing reports a capability it does not have.
//
// A virtual function is not recognised (the RCC_IOV_FUNC_IDENTIFIER offset for NBIO 2.3 is not in the document): the device is driven as
// bare metal; the open gap is in the status file.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreNbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xNbio.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint16_t kAmdVendorId = 0x1002;
inline constexpr uint8_t kRegisterBar = 5;
inline constexpr uint8_t kDoorbellBar = 2;
inline constexpr uint8_t kVramBar = 0;
inline constexpr uint64_t kRegisterWindowBytes = 0x80000;   // 6.1: the 512 KiB register BAR (the HDP remap page is its last 4 KiB)
inline constexpr uint64_t kDoorbellWindowBytes = 0x2000;    // the kernel's doorbell pages (the KIQ, the rings, the IH slot 0x178 * 2)

// The size of a memory BAR by the PCI sizing protocol (all-ones written with memory decode off, the old value and the command register
// restored); 0 for an I/O BAR or one that decodes nothing.
uint64_t pci_bar_bytes(const IPciBus& pci, PciAddress address, uint8_t index);

struct DeviceFacts {
  const ChipInfo* chip = nullptr;
  uint8_t pci_revision = 0;
  uint64_t vram_bytes = 0;
  uint64_t visible_vram_bytes = 0;   // the part of VRAM the CPU reaches through BAR 0
  uint64_t reserved_vram_bytes = 0;  // the pre-OS reservation at offset 0 (9.2 step 4)
};

class AmdNavi1xDevice final : public driver::IDriverInstance, public IGpuProbe, private IAmdNavi1xGartTlb {
 public:
  explicit AmdNavi1xDevice(const driver::DriverBindContext& context);
  ~AmdNavi1xDevice() { teardown(); }
  AmdNavi1xDevice(const AmdNavi1xDevice&) = delete;
  AmdNavi1xDevice& operator=(const AmdNavi1xDevice&) = delete;

  // --- IDriverInstance and IGpuProbe
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_.c_str(); }
  bool start() override;
  void stop() override;
  bool suspend() override;
  bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  int32_t temperature_millicelsius() override { return -1; }   // unknown: the SMU metrics table is not read yet (15.6, open gap)

  const DeviceFacts& facts() const { return facts_; }
  const IpLayout& layout() const { return layout_; }
  AmdNavi1xMemory* memory() { return memory_ ? memory_.get() : nullptr; }
  AmdNavi1xGmc* gmc() { return gmc_ ? gmc_.get() : nullptr; }
  const AmdNavi1xFirmware* firmware() const { return firmware_ ? firmware_.get() : nullptr; }

 private:
  bool flush_gart_tlb() override;
  [[nodiscard]] bool fail(const char* status, const char* detail = nullptr);
  [[nodiscard]] bool map_windows();
  [[nodiscard]] bool read_firmware();
  [[nodiscard]] bool bring_up_memory();
  void teardown();

  driver::DriverBindContext context_;
  FixedString<96> status_;
  FixedString<64> name_;
  bool started_ = false;
  DeviceFacts facts_;
  driver::MmioRegisterSpace register_storage_, doorbell_storage_;
  driver::IRegisterSpace* registers_ = nullptr;
  driver::IRegisterSpace* doorbells_ = nullptr;
  uint64_t doorbell_bus_ = 0;
  ByteView vram_cpu_;
  UniquePointer<amd_core::AmdCoreMmio> mmio_;
  UniquePointer<AmdNavi1xGc> gc_;
  UniquePointer<ByteBuffer> discovery_binary_;
  UniquePointer<amd_core::DiscoveryTable> discovery_table_;
  IpLayout layout_;
  UniquePointer<amd_core::AmdCoreNbio> nbio_core_;
  UniquePointer<AmdNavi1xNbio> nbio_;
  UniquePointer<AmdNavi1xFirmware> firmware_;
  UniquePointer<AmdNavi1xMemory> memory_;
  UniquePointer<AmdNavi1xGmc> gmc_;
};

UniquePointer<driver::IDriverInstance> create_amd_navi1x(const driver::DriverBindContext& context);
void register_amd_navi1x(driver::DriverRegistry& registry);

}  // namespace hardware::amd_navi1x
