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

// Which falcons a chip has and how each is reached (docs/Hardware/Nvidia/Falcon.md sections 1 and 4, Falcon.Registers.md "Engine falcon
// bases"): the chip classification from the chipset number (PMC_BOOT_0 bits 28:20), and one NvFalconConfig per engine falcon, which is
// everything the core (NvFalcon.hpp) needs to know that differs between falcons: base, PFALCON2 window, how it is reset, how its memory
// scrubbing is awaited, where its FB interface and debug-mode register are.
//
// What the family unit adds: the PTOP-reported base of SEC2 (GP102..GV100) and NVDEC (GM107..TU1xx), and the PMC or PTOP enable mask of the
// falcons whose bit is not in the document's PMC map (SEC2, NVDEC, and every falcon from Turing on). NvFalconEngineSpec carries them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconStatus.hpp"

namespace hardware::nv_falcon {

// Section 1, "Generations, by what the host must do to run code".
enum class NvFalconGeneration : uint8_t {
  Unsecured,        // G98..GM107: the host loads every falcon itself
  SecureBootPmu,    // GM200, GM204, GM206, GP100, GM20B, GP10B: HS ACR on the PMU
  SecureBootSec2,   // GP102..GP108, GV100: HS ACR on SEC2, SEC2's LS RTOS boots FECS/GPCCS
  TuringAcr,        // TU102..TU117: AHESASC on SEC2, ASB on GSP
  AmperePkc,        // GA102..GA107: HS images verified by the boot ROM, DMA loading only
  GspRmOnly,        // GA100, AD10x: the host only boots GSP-RM (the document's ACR table has no entry for them)
  Fsp,              // GH100 and later: FSP boot ROM / firmware, EMEM queues
};

enum class NvFalconEngine : uint8_t { Pmu, Sec, Sec2, Gsp, Fsp, Nvdec, Msvld, Mspdec, Msppp, Ce, Fecs, Gpccs };

struct NvFalconChip {
  uint32_t chipset = 0;
  const char* name = "";          // lower-case code name, as in linux-firmware's nvidia/<name>/ ("gm200", "gk110b", "mcp77")
  NvFalconGeneration generation = NvFalconGeneration::Unsecured;
  bool version0 = false;          // chipset < 0xa3, 0xaa, 0xac: no HWCFG1, every falcon is version 0 (section 1)
  bool tegra = false;             // GK20A, GM20B, GP10B
  bool gt215_pmu = false;         // GT215-class PMU: reset through 0x022210 bit 0, PMC_INTR bit 0x00040000 (section 4)
  bool has_pmu = false;           // GT215 and later, except GF117 (no PMU) and the chips where GSP-RM hides it
  bool ga100_or_later = false;    // INTR_RETRIGGER, the 0x1fa81c WPR registers, fuse versions
  bool ga102_or_later = false;    // reset_ready, BCR_CTRL core select, HWCFG2 scrubbing, the PKC boot ROM
  uint16_t pmu_ticks_per_us = 0;  // nouveau fuc firmware HW_TICKS_PER_US (section 4): 203 GT215/GF100, 324 GF119..GM107, 0 otherwise
};

constexpr uint32_t nv_chipset_from_boot0(uint32_t boot0) { return (boot0 & 0x1ff00000u) >> 20; }

// The chip's falcon facts, or false for a chipset the document does not cover (pre-G98 parts have no falcons).
[[nodiscard]] bool nv_falcon_chip(uint32_t chipset, NvFalconChip* out);

// How the scrubbing of IMEM/DMEM after a reset is awaited (section 6, "Polling and timeouts").
enum class NvFalconScrub : uint8_t {
  None,          // version 0..2 engines: nothing to wait for
  Legacy,        // GT215..GM107 PMU: DMACTL & 0x6 == 0, 2 s
  Dmactl,        // GM200..TU1xx: DMACTL bits 2:1 clear, 10 ms
  Hwcfg2,        // GA102+: HWCFG2 bit 12 clear, 20 ms
};

// How the instance bind state (7.2) is read.
enum class NvFalconBindState : uint8_t {
  Register,      // bits 14:12 of falcon + 0x0dc
  Icd,           // GM200 PMU: ICD_CMD = 0x30e, bits 14:12 of ICD_RDATA
};

struct NvFalconConfig {
  const char* name = "falcon";
  NvFalconEngine engine = NvFalconEngine::Pmu;
  uint32_t base = 0;                 // BAR0 offset of the 4 KiB falcon window
  uint32_t falcon2 = 0;              // offset of the PFALCON2 window from the base (0x1000, NVDEC GA102 0x1c00); 0 = none
  uint32_t pmc_enable = 0;           // PMC_ENABLE (0x000200) bits of the engine; 0 = not in the PMC map
  uint32_t reset_register = 0;       // a BAR0 register whose bit 0 is toggled to reset (GT215 PMU 0x022210); 0 = none
  uint32_t debug_register = 0;       // BAR0 offset of the debug-mode register (bit 20, section 8.3); 0 = none
  uint32_t fbif = 0x600;             // the FB interface (TRANSCFG, FBIF_CTL): 0x600, the PMU's at 0xe00
  uint32_t pmc_interrupt = 0;        // the falcon's bit in PMC_INTR on pre-Volta parts; 0 = from PTOP / the Turing+ tree
  uint32_t instance = 0;             // CE instance number (GF100 writes it to falcon + 0x084), 0 otherwise
  NvFalconScrub scrub = NvFalconScrub::Dmactl;
  NvFalconBindState bind_state = NvFalconBindState::Register;
  bool engine_reset = false;         // falcon + 0x3c0 bit 0 (GP102+ falcons that have one)
  bool reset_prep = false;           // GA102+: poll HWCFG2 reset_ready before a PMC or engine reset
  bool core_select = false;          // GA102+: select the falcon core through BCR_CTRL before reset
  bool bind_interrupt = false;       // the bind state counts as 5 only once IRQSTAT bit 3 is set too (SEC2, GSP)
  bool retrigger = false;            // GA100+: INTR_RETRIGGER after an interrupt was handled
  bool riscv = false;                // has a RISC-V core next to the falcon (TU102+ SEC2, GSP, NVDEC; GA102+)
  bool riscv_ga102_layout = false;   // RISC-V registers at the GA102 PFALCON2 offsets (0x388, 0x528/0x52c) instead of TU102's
  bool version0 = false;             // a chip without HWCFG1: version 0
  bool secret_v0 = false;            // version 0 and the falcon with the secret key (SEC at 0x087000)
  bool emem = false;                 // has EMEM (GP102+ SEC2, FSP)
  bool pmu_bind = false;             // binds its instance through PWR_FBIF_TRANSCFG and PMU_NEW_INSTBLK (7.2, PMU variant)
};

// What the family unit knows from PTOP and passes in.
struct NvFalconEngineSpec {
  uint32_t ptop_base = 0;       // SEC2 GP102..GV100 and NVDEC GM107..TU1xx: the base PTOP reports (required for those)
  uint32_t enable_mask = 0;     // the PMC/PTOP enable bits where the document's PMC map has none (SEC2, NVDEC, Turing+); 0 = none
  uint32_t instance = 0;        // CE instance (0 or 1 on GF100)
};

// The configuration of one engine falcon on a chip. Unsupported when the chip has no such falcon (or the document says the host must not
// touch it: the PMU on chips where only GSP-RM runs), BadArgument when the PTOP base the engine needs is missing.
[[nodiscard]] NvFalconStatus nv_falcon_config(const NvFalconChip& chip, NvFalconEngine engine, const NvFalconEngineSpec& spec, NvFalconConfig* out);

}  // namespace hardware::nv_falcon
