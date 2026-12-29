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

// One GFX9 GPU (docs/Hardware/AMD/Vega.md), as far as section 18 steps 1 and 2 go:
//   - identification (1.1, 1.2) from the PCI ID and the NBIO strap, the external revision, GB_ADDR_CONFIG (5.3), the VRAM size (7.2 step
//     3); for Renoir and Green Sardine the on-chip IP discovery table is read and checked against the bases of 4.2 (AmdGfx9Discovery);
//   - the register BAR (BAR 5), the doorbell BAR (BAR 2, the 4 KiB every doorbell of 4.3 lies in) and the frame-buffer BAR (BAR 0, at
//     the size the Resizable BAR capability reports; without it VRAM is reached through MM_INDEX);
//   - the VBIOS frame-buffer reservation of 9.9, the MC windows of 7.2 step 4, the VRAM heap and the GART table in VRAM, and the GTT on
//     it (AmdGfx9Memory);
//   - the probe (IGpuProbe): VRAM size and the temperature of 15.7 (AmdGfx9FwDevice).
// The engine bring-up of section 18 steps 3-11 (NBIO, GMC hardware init, IH, PSP, GC, SDMA) runs from here once the PSP load (8.2) is
// wired (status file, P1). Until then the instance changes no register: it reads, and it writes only VRAM it reserved (the GART table).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Discovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9FwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Nbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9VramAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_gfx9 {

inline constexpr uint8_t kRegisterBar = 5;                 // 4.1: the register BAR of SOC15 parts
inline constexpr uint64_t kRegisterBarBytes = 0x80000;     // 512 KiB
inline constexpr uint8_t kPciClassDisplay = 0x03;

// What start() learned and placed.
struct DeviceFacts {
  Identity identity;
  uint32_t external_revision = 0;
  uint32_t gb_addr_config = 0;
  uint64_t vram_bytes = 0;
  // 18 step 1 (Renoir, Green Sardine): the discovery check.
  bool discovery_checked = false;
  DiscoveryCheck discovery;
  // 18 step 2.
  uint64_t vram_aperture_bytes = 0;    // BAR 0 as mapped (0: VRAM through MM_INDEX only)
  bool doorbells_mapped = false;
  PreOsDisplay pre_os;
  amd_core::StolenVram stolen;         // the 9.9 reservation from VRAM offset 0
  bool memory_placed = false;          // the heap, the MC windows and the GART table exist
  FbInfo fb;
  amd_core::McLayout layout;
  uint64_t gart_table_offset = 0;      // VRAM byte offset of the GART table
};

class AmdGfx9Device final : public driver::IDriverInstance, public IGpuProbe, private IGartFlush {
 public:
  explicit AmdGfx9Device(const driver::DriverBindContext& context);
  AmdGfx9Device(const AmdGfx9Device&) = delete;
  AmdGfx9Device& operator=(const AmdGfx9Device&) = delete;

  // --- IDriverInstance and IGpuProbe
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_; }
  bool start() override;
  void stop() override;
  // Nothing in the device is enabled by this instance; the GART table in VRAM is rebuilt on resume.
  bool suspend() override { return started_; }
  bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  // 15.7: CTF_TEMP on Vega 10/12/20; the other chips read it from the SMU metrics table, which needs the running SMU (-1 until then).
  int32_t temperature_millicelsius() override;

  const DeviceFacts& facts() const { return facts_; }
  AmdGfx9Gc* gc() { return gc_ ? gc_.get() : nullptr; }
  AmdGfx9Gtt* gtt() { return gtt_ ? gtt_.get() : nullptr; }
  AmdGfx9VramHeap* vram_heap() { return heap_ ? heap_.get() : nullptr; }
  AmdGfx9Gart& gart() { return gart_; }
  AmdGfx9FwDevice* fw_device() { return fw_ ? fw_.get() : nullptr; }
  driver::IRegisterSpace* doorbells() { return doorbells_; }
  const amd_core::DiscoveryTable* discovery_table() const { return discovery_ ? discovery_.get() : nullptr; }

 private:
  // IGartFlush: the HDP flush; the TLB flush once the GART is enabled.
  [[nodiscard]] bool gart_changed() override;

  [[nodiscard]] bool fail(const char* status);
  void release_all();
  [[nodiscard]] bool read_facts();
  [[nodiscard]] bool check_discovery_table();
  void map_apertures();
  // 9.9 and 7.2 step 4. A status text on failure, nullptr on success.
  [[nodiscard]] const char* place_memory();

  driver::DriverBindContext context_;
  const char* status_ = "not started";
  const char* memory_note_ = "identified";   // the status when start() succeeded without placing VRAM
  FixedString<64> name_;
  bool started_ = false;
  bool gart_enabled_ = false;
  driver::MmioRegisterSpace mmio_storage_;
  driver::MmioRegisterSpace vram_storage_;
  driver::MmioRegisterSpace doorbell_storage_;
  driver::IRegisterSpace* bar_ = nullptr;
  driver::IRegisterSpace* vram_aperture_ = nullptr;
  driver::IRegisterSpace* doorbells_ = nullptr;
  UniquePointer<amd_core::AmdCoreMmio> mmio_;
  UniquePointer<AmdGfx9Gc> gc_;
  UniquePointer<amd_core::DiscoveryTable> discovery_;
  UniquePointer<AmdGfx9Nbio> nbio_;
  UniquePointer<AmdGfx9Gmc> gmc_;
  UniquePointer<AmdGfx9VramAccess> vram_;
  UniquePointer<AmdGfx9VramHeap> heap_;
  AmdGfx9Gart gart_;
  UniquePointer<AmdGfx9Gtt> gtt_;
  UniquePointer<AmdGfx9FwDevice> fw_;
  DeviceFacts facts_;
};

UniquePointer<driver::IDriverInstance> create_amd_gfx9(const driver::DriverBindContext& context);
void register_amd_gfx9(driver::DriverRegistry& registry);

}  // namespace hardware::amd_gfx9
