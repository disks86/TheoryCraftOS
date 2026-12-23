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

// Identification of an R600 or R700 (docs/Hardware/AMD/R600R700.md sections 1, 3.4, 4, 5.2 and 8.1): the 132 device ids of the
// PciIds companion with their family, flags and product name, the per-chip capacity table the bring-up programs, the wavefront and
// stack-row sizes, the vertex cache, display engine and UVD generation, the board predicates (dual-GPU, IGP without UVD), the register
// offsets that differ between the two generations, and the firmware file names and sizes.
//
// Everything here is a pure function of the device id and the PCI facts: no register is touched. The family order and the generic
// predicates come from the RadeonKmsCore unit (hardware::amd_radeon::AmdRadeonChip), which the chip carries so that the shared code of
// that unit (register access, memory placement, rings) can be handed the same object.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"

namespace hardware::amd_r600 {

using amd_radeon::Family;

// One row of the generated device table (AmdR600PciIds.inc).
struct AmdR600DeviceRow {
  uint16_t device;
  Family family;
  bool mobility;     // Linux RADEON_IS_MOBILITY
  bool igp;          // Linux RADEON_IS_IGP
  const char* product;
};

// Section 3.4: the sizing values the kernel programs at bring-up (driver constants, not read from the chip).
struct AmdR600Capacity {
  uint8_t quad_pipes;
  uint8_t tile_pipes;
  uint8_t simds;
  uint8_t backends;
  uint16_t gprs;
  uint16_t threads;
  uint16_t stack_entries;
  uint8_t hw_contexts;
  uint8_t gs_threads;
  uint8_t cf_fetch_units;   // "CF fetch units" (sq_num_cf_insts)
};

// Section 7.6: the additional R7xx sizing constants (zero on R6xx).
struct AmdR600ExportSizes {
  uint16_t colour;
  uint16_t position;
  uint16_t smx;
  uint8_t sets;
  uint16_t sc_prim_fifo;
  uint16_t sc_hiz_tile_fifo;
  uint16_t sc_earlyz_tile_fifo;
};

enum class AmdR600Generation : uint8_t { R6xx, R7xx };
enum class AmdR600Display : uint8_t { Dce2, Dce3, Dce32 };
enum class AmdR600Uvd : uint8_t { None, V1_0, V2_2 };

// Section 8.1: the files of a chip (relative to the firmware directory, as linux-firmware names them). Null: the chip has none.
struct AmdR600FirmwareNames {
  const char* pfp;
  const char* me;
  const char* rlc;
  const char* smc;
  const char* uvd;
};
// Section 8.1: exact sizes in bytes (the loader checks the file size). SMC: the image size before rounding (0: none).
struct AmdR600FirmwareSizes {
  uint32_t pfp_bytes;
  uint32_t me_bytes;
  uint32_t rlc_bytes;
  uint32_t smc_bytes;
};

// What the PCI probe found (section 1.2, section 4).
struct AmdR600ProbeFacts {
  uint16_t device_id = 0;
  uint16_t subsystem_vendor = 0;
  uint16_t subsystem_device = 0;
  bool agp_capability = false;    // an AGP capability: the board is AGP
  bool pcie_capability = false;   // a PCI Express capability
};

class AmdR600Chip {
 public:
  // The chip of a device id of the PciIds companion; false (and `out` untouched) for any other id.
  [[nodiscard]] static bool identify(const AmdR600ProbeFacts& facts, AmdR600Chip* out);
  // The row of a device id (for tests and logs); false when the id is not one of the 132.
  [[nodiscard]] static bool find_row(uint16_t device_id, AmdR600DeviceRow* out);
  static uint32_t row_count();
  [[nodiscard]] static bool row_at(uint32_t index, AmdR600DeviceRow* out);

  AmdR600Chip() = default;

  Family family() const { return family_; }
  uint16_t device_id() const { return device_; }
  const char* product() const { return product_; }
  const char* family_name() const;
  // The RadeonKmsCore view of the same chip (family, flags with the bus flag of the probe).
  const amd_radeon::AmdRadeonChip& radeon() const { return radeon_; }

  bool r7xx() const { return family_ >= Family::RV770; }
  AmdR600Generation generation() const { return r7xx() ? AmdR600Generation::R7xx : AmdR600Generation::R6xx; }
  bool is(Family family) const { return family_ == family; }
  bool at_least(Family family) const { return family_ >= family; }
  bool mobility() const { return mobility_; }
  bool igp() const { return igp_; }
  bool agp() const { return agp_; }
  bool pcie() const { return pcie_; }

  // Section 1.1.
  AmdR600Display display() const;
  AmdR600Uvd uvd() const;          // None for R600 and for the IGPs listed in 1.2
  // Section 1.1 / 16: RV610, RV620, RS780, RS880 and RV710 have no vertex cache.
  bool has_vertex_cache() const;
  // Section 1.2: the dual-GPU ("X2") boards.
  bool dual_gpu_board() const;
  // Section 1.2 / 7.3: device 994E selects the rv770ce golden table (the id is in no list; identify() never returns it, so this is
  // only reachable through for_tests()).
  bool rv770ce() const { return device_ == 0x994E; }
  // Section 3.4.
  AmdR600Capacity capacity() const;
  AmdR600ExportSizes export_sizes() const;
  // Section 3.4: pixels per wavefront (16, 32 or 64), and section 11.10: E, the stack-row width (8 for wavefront 16 and 32, else 4).
  uint32_t wavefront_size() const;
  uint32_t stack_row_elements() const { return wavefront_size() <= 32 ? 8 : 4; }
  // Section 4: the DMA mask: 40 bits on PCIe and IGP boards, 32 bits on AGP and plain-PCI boards.
  uint32_t dma_address_bits() const { return agp_ || (!pcie_ && !igp_) ? 32 : 40; }
  // Section 3.3: the MC address space is 32 bits on every chip here.
  static constexpr uint32_t kMcAddressBits = 32;
  // Section 4: BAR indices and the minimum register aperture.
  static constexpr uint32_t kFramebufferBar = 0;
  static constexpr uint32_t kRegisterBar = 2;
  static constexpr uint32_t kMinRegisterAperture = 0x10000;

  // Section 8.1.
  AmdR600FirmwareNames firmware_names() const;
  AmdR600FirmwareSizes firmware_sizes() const;

  // A chip of a given family and device id without the table (tests: the rv770ce id, made-up boards).
  static AmdR600Chip for_tests(Family family, uint16_t device_id, bool igp = false, bool agp = false, bool pcie = true);

 private:
  Family family_ = Family::R600;
  uint16_t device_ = 0;
  bool mobility_ = false, igp_ = false, agp_ = false, pcie_ = false;
  const char* product_ = "";
  amd_radeon::AmdRadeonChip radeon_;
};

// Section 5.2: the registers whose offset differs between the generations.
struct AmdR600GenerationRegisters {
  uint32_t vm_context0_fault_default;     // VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR
  uint32_t vm_context0_table_base;        // VM_CONTEXT0_PAGE_TABLE_BASE_ADDR
  uint32_t vm_context0_table_start;       // VM_CONTEXT0_PAGE_TABLE_START_ADDR
  uint32_t vm_context0_table_end;         // VM_CONTEXT0_PAGE_TABLE_END_ADDR
  uint32_t mc_fb_location;                // MC_VM_FB_LOCATION
  uint32_t mc_agp_top, mc_agp_bot, mc_agp_base;
  uint32_t mc_aperture_low, mc_aperture_high, mc_aperture_default;
  uint32_t ramcfg;                        // RAMCFG / MC_ARB_RAMCFG
  uint32_t citf_cntl;                     // CITF_CNTL / MC_CITF_CNTL (7.4 MC stop)
  uint32_t dma_tiling_config;             // DMA_TILING_CONFIG
  uint32_t srbm_soft_reset_dma;           // the DMA bit of SRBM_SOFT_RESET
  uint32_t sx_debug_1;                    // SX_DEBUG_1
  uint32_t upll_func_cntl, upll_func_cntl_2, upll_func_cntl_3;   // _3 is 0 on R6xx (none)
  uint32_t thermal_status, thermal_int;   // CG_THERMAL_STATUS / CG_MULT_THERMAL_STATUS, CG_THERMAL_INT
};
const AmdR600GenerationRegisters& generation_registers(AmdR600Generation generation);

}  // namespace hardware::amd_r600
