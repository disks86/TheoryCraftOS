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

// NBIO 7.9 of the MI300 family (docs/Hardware/AMD/Vega.md 1.5, Vega.Mi300.md 3 step 1, 6.3 steps 2 and 5, 7.2):
//   - common init: XCC_DOORBELL_FENCE on AID 0 (0xFF & ~xcc_mask) and SHUB_SLV_MODE on every other AID (through SMN),
//     BIFC_GFX_INT_MONITOR_MASK = 0x7FF, BACO_EN / BACO_DUMMY_EN cleared on each AID (bare metal), the HDP flush remap into the MMIO
//     hole at byte 0x1A000 (bare metal, 4 KiB CPU pages), the doorbell aperture (BIFC_DOORBELL_ACCESS_EN_PF = 0xFFFFF,
//     RCC_DOORBELL_APER_EN = 1), then every SDMA engine's doorbell route (bare metal);
//   - the doorbell routes of 7.2: DOORBELL0_CTRL_ENTRY_n on NBIO 0 and S2A_DOORBELL_ENTRY_n_CTRL on the owning AID, for SDMA, IH and VCN
//     (values from AmdGfx9Mi300Topology);
//   - the IH steps (IAmdGfx9IhNbio): BIF_BX0_INTERRUPT_CNTL2 / INTERRUPT_CNTL and the IH route;
//   - the doorbell self-ring aperture, the MMIO HDP flush (Vega.md 10.4) and the fini (aperture off).
// A hypervisor programs the routes of a VF, so a VF writes none of them (the calls succeed and write nothing, as on the hardware the VF
// has no access to those registers).
//
// Threads: one kernel::Mutex serializes every sequence (read-modify-writes, and the shared PCIE_INDEX2 pair of the SMN path).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Ih.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Mmio.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_gfx9 {

inline constexpr uint32_t kMi300DoorbellAccessEnPf = 0xFFFFF;
inline constexpr uint32_t kMi300HdpRemapMemFlushByte = kMi300MmioRemapOffset;        // remap offset + 0
inline constexpr uint32_t kMi300HdpRemapRegFlushByte = kMi300MmioRemapOffset + 4;    // remap offset + 4
inline constexpr uint32_t kMi300BacoClearBits = (1u << 0) | (1u << 2);              // BACO_EN, BACO_DUMMY_EN
inline constexpr uint32_t kMi300SelfringCntlEnable = (1u << 0) | (1u << 1);         // EN | MODE, SIZE 0

struct Mi300NbioConfig {
  bool virtual_function = false;
  uint32_t cpu_page_bytes = 4096;   // the HDP remap only with 4 KiB pages
};

class AmdGfx9Mi300Nbio final : public IAmdGfx9IhNbio {
 public:
  AmdGfx9Mi300Nbio(AmdGfx9Mi300Mmio& mmio, const Mi300NbioConfig& config) : mmio_(mmio), config_(config) {}
  AmdGfx9Mi300Nbio(const AmdGfx9Mi300Nbio&) = delete;
  AmdGfx9Mi300Nbio& operator=(const AmdGfx9Mi300Nbio&) = delete;

  // Vega.Mi300.md 3 step 1 in order (see the file comment). Stops at the first failure: kDeviceLost when the fence reads all-ones,
  // kFirmware when an SMN access of another AID was refused, kMissingBase from the register access.
  [[nodiscard]] Mi300Status common_init();
  bool hdp_remapped() const { return hdp_remapped_; }

  // 7.2: one SDMA engine's route (logical engine), every engine's, a VCN instance's on AID `aid`. Bare metal only (a VF: kOk, nothing).
  [[nodiscard]] Mi300Status set_sdma_doorbell_range(uint32_t logical_engine);
  [[nodiscard]] Mi300Status set_all_sdma_doorbell_ranges();
  [[nodiscard]] Mi300Status set_vcn_doorbell_range(Mi300Gc gc, uint32_t aid, uint32_t vcn_doorbell_dword);
  // The IH route on NBIO 0 / AID 0, size 0 without doorbells (6.3 step 5).
  [[nodiscard]] Mi300Status set_ih_doorbell_range(bool use_doorbell);
  // 6.3 step 2: INTERRUPT_CNTL2 = dummy page >> 8; INTERRUPT_CNTL IH_DUMMY_RD_OVERRIDE = 0, IH_REQ_NONSNOOP_EN = 0. kBadConfig for an
  // address that is not 256-byte aligned or above 40 bits.
  [[nodiscard]] Mi300Status program_interrupt_control(uint64_t dummy_page_bus_address);

  // 7.2 last paragraph: LOW / HIGH = the doorbell BAR's bus address, CNTL = EN | MODE; disable writes CNTL = 0. Bare metal only.
  [[nodiscard]] Mi300Status set_selfring_aperture(bool enable, uint64_t doorbell_bus_address);
  // Fini and suspend: the doorbell aperture and the self-ring aperture off.
  [[nodiscard]] Mi300Status fini();

  // Vega.md 10.4: 0 to the remapped flush register (or BIF_BX_DEV0_EPF0_VF0_HDP_MEM_COHERENCY_FLUSH_CNTL without a remap), then
  // RCC_CONFIG_MEMSIZE as the posting read.
  void hdp_flush();
  // The BAR word the HDP flush writes (the remapped register in the MMIO hole when remapped).
  Optional<uint32_t> hdp_flush_word() const;

  // IAmdGfx9IhNbio (AmdGfx9Ih init with ih_profile_mi300()).
  bool ih_interrupt_control(uint64_t dummy_page_bus_address) override {
    return program_interrupt_control(dummy_page_bus_address) == Mi300Status::kOk;
  }
  bool ih_doorbell_range(uint32_t ih_doorbell_index, bool enable) override;

 private:
  [[nodiscard]] Mi300Status write_route(const Mi300DoorbellRoute& route);
  [[nodiscard]] Mi300Status sdma_range_locked(uint32_t logical_engine);

  AmdGfx9Mi300Mmio& mmio_;
  Mi300NbioConfig config_;
  kernel::Mutex mutex_;
  bool hdp_remapped_ = false;
};

}  // namespace hardware::amd_gfx9
