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

// The device side of the INFO query (AmdNavi3xInfoDevice) over a running bring-up (AmdNavi3xBringUp):
//
//   - build_info_facts: what DEV_INFO and the other queries report and what does not change until the next stop or suspend: the GC 11
//     fields of fill_device_state (identity, the gc_info limits, the active units and TCC harvest GC init read, the discovery cache sizes,
//     the MALL), the common fields of fill_common_state (the video BIOS's core reference clock with the APU correction of 15.6, the DPM range
//     of the SMU or the boot clocks, the memory type and width of vram_info / integratedsysteminfo), the IP versions and instances of the
//     discovery table, the firmware versions, GB_ADDR_CONFIG, the video BIOS, the SMU back end and the pstate clocks;
//   - AmdNavi3xInfoHost: the live parts (the golden TSC, the rings that passed their tests, the kernel's memory, GFXOFF and the metrics table
//     through the SMU, the GC registers).
//
// The PCIe generation and width masks are not read (no link-capability query in this unit: status file), so DEV_INFO reports PCIe gen 0.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInfoDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xVbios.hpp"

namespace hardware::amd_navi3x {

enum class InfoFactsError : uint8_t {
  kNone,
  kBadConfig,     // no chip, discovery table or GC facts (GC init has not run)
  kDeviceState,   // fill_device_state refused the units (status file)
  kCacheInfo,     // the discovery binary's GC table is truncated or malformed
};
const char* info_facts_error_name(InfoFactsError error);

struct InfoFactsInputs {
  const ChipInfo* chip = nullptr;
  const amd_core::DiscoveryTable* table = nullptr;
  ConstByteView discovery_binary;              // the bytes the table was parsed from (the gc_info cache fields); empty: none
  uint16_t device_id = 0;
  uint8_t pci_revision = 0, silicon_revision = 0;
  const GcStepFacts* gc = nullptr;             // GC init's facts (AmdNavi3xGcBlock::step_facts)
  FirmwareVersionInputs firmware;
  bool mes_running = false;
  const AmdNavi3xSmu* smu = nullptr;           // null or not running: no DPM, no sensors
  const AmdNavi3xVbios* vbios = nullptr;       // null: no video BIOS
  uint32_t bios_scratch4 = 0;                  // BIOS_SCRATCH_4 (vram_info's module id)
  bool sriov_vf = false, passthrough = false;
};
[[nodiscard]] InfoFactsError build_info_facts(const InfoFactsInputs& in, InfoDeviceFacts* out);

struct InfoHostConfig {
  uint32_t smuio_segment1 = 0;                 // the golden TSC's SMUIO segment base (IP discovery); 0: no timestamp
  uint64_t real_vram = 0, visible_vram = 0;    // RCC_CONFIG_MEMSIZE and the CPU window
  const uint32_t* vram_lost = nullptr;         // the instance's VRAM-lost counter (15.4)
  QueueMode queue_mode = QueueMode::kKernelOnly;   // 16.5: ready_rings() offers no kernel ring in the user-queues-only mode
};

class AmdNavi3xInfoHost final : public IInfoDeviceHost {
 public:
  AmdNavi3xInfoHost(AmdNavi3xBringUp& bring_up, driver::IRegisterSpace& registers, const InfoHostConfig& config)
      : bring_up_(bring_up), registers_(registers), config_(config) {}

  Optional<uint64_t> timestamp() override;
  uint32_t ready_rings(uint32_t hw_ip) override;
  amd_core::AmdInfoMemory memory() override;
  uint32_t vram_lost() override { return config_.vram_lost ? *config_.vram_lost : 0; }
  AmdNavi3xGc* gc() override;
  [[nodiscard]] amd_fw::SmuStatus set_gfxoff(bool allow) override;
  uint32_t metrics_bytes() override;
  [[nodiscard]] amd_fw::SmuStatus read_metrics(ByteView out) override;

 private:
  AmdNavi3xBringUp& bring_up_;
  driver::IRegisterSpace& registers_;
  InfoHostConfig config_;
};

}  // namespace hardware::amd_navi3x
