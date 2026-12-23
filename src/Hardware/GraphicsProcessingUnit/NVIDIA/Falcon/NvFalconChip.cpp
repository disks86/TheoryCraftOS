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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconRegisters.hpp"

namespace hardware::nv_falcon {
namespace {

using G = NvFalconGeneration;

struct ChipRow {
  uint16_t chipset;
  G generation;
  const char* name;   // the directory name linux-firmware and nouveau use (nvidia/<name>/...)
};

// Every chip the document's generations cover, by chipset number (the numbers are those of the family documents: NV50Tesla.md,
// NVC0Fermi.md, NVE0Kepler.md, MaxwellPascal.md, TuringAndLater.md). Sorted.
constexpr ChipRow kChips[] = {
    {0x098, G::Unsecured, "g98"}, // G98
    {0x0a3, G::Unsecured, "gt215"}, // GT215
    {0x0a5, G::Unsecured, "gt216"}, // GT216
    {0x0a8, G::Unsecured, "gt218"}, // GT218
    {0x0aa, G::Unsecured, "mcp77"}, // MCP77/78
    {0x0ac, G::Unsecured, "mcp79"}, // MCP79/7A
    {0x0af, G::Unsecured, "mcp89"}, // MCP89
    {0x0c0, G::Unsecured, "gf100"}, // GF100
    {0x0c1, G::Unsecured, "gf108"}, // GF108
    {0x0c3, G::Unsecured, "gf106"}, // GF106
    {0x0c4, G::Unsecured, "gf104"}, // GF104
    {0x0c8, G::Unsecured, "gf110"}, // GF110
    {0x0ce, G::Unsecured, "gf114"}, // GF114
    {0x0cf, G::Unsecured, "gf116"}, // GF116
    {0x0d7, G::Unsecured, "gf117"}, // GF117
    {0x0d9, G::Unsecured, "gf119"}, // GF119
    {0x0e4, G::Unsecured, "gk104"}, // GK104
    {0x0e6, G::Unsecured, "gk106"}, // GK106
    {0x0e7, G::Unsecured, "gk107"}, // GK107
    {0x0ea, G::Unsecured, "gk20a"}, // GK20A
    {0x0f0, G::Unsecured, "gk110"}, // GK110
    {0x0f1, G::Unsecured, "gk110b"}, // GK110B
    {0x106, G::Unsecured, "gk208b"}, // GK208B
    {0x108, G::Unsecured, "gk208"}, // GK208
    {0x117, G::Unsecured, "gm107"}, // GM107
    {0x118, G::Unsecured, "gm108"}, // GM108
    {0x120, G::SecureBootPmu, "gm200"}, // GM200
    {0x124, G::SecureBootPmu, "gm204"}, // GM204
    {0x126, G::SecureBootPmu, "gm206"}, // GM206
    {0x12b, G::SecureBootPmu, "gm20b"}, // GM20B
    {0x130, G::SecureBootPmu, "gp100"}, // GP100
    {0x132, G::SecureBootSec2, "gp102"}, // GP102
    {0x134, G::SecureBootSec2, "gp104"}, // GP104
    {0x136, G::SecureBootSec2, "gp106"}, // GP106
    {0x137, G::SecureBootSec2, "gp107"}, // GP107
    {0x138, G::SecureBootSec2, "gp108"}, // GP108
    {0x13b, G::SecureBootPmu, "gp10b"}, // GP10B
    {0x140, G::SecureBootSec2, "gv100"}, // GV100
    {0x162, G::TuringAcr, "tu102"}, // TU102
    {0x164, G::TuringAcr, "tu104"}, // TU104
    {0x166, G::TuringAcr, "tu106"}, // TU106
    {0x167, G::TuringAcr, "tu117"}, // TU117
    {0x168, G::TuringAcr, "tu116"}, // TU116
    {0x170, G::GspRmOnly, "ga100"}, // GA100
    {0x172, G::AmperePkc, "ga102"}, // GA102
    {0x173, G::AmperePkc, "ga103"}, // GA103
    {0x174, G::AmperePkc, "ga104"}, // GA104
    {0x176, G::AmperePkc, "ga106"}, // GA106
    {0x177, G::AmperePkc, "ga107"}, // GA107
    {0x180, G::Fsp, "gh100"},     // GH100
    {0x192, G::GspRmOnly, "ad102"}, // AD102
    {0x193, G::GspRmOnly, "ad103"}, // AD103
    {0x194, G::GspRmOnly, "ad104"}, // AD104
    {0x196, G::GspRmOnly, "ad106"}, // AD106
    {0x197, G::GspRmOnly, "ad107"}, // AD107
    {0x1a0, G::Fsp, "gb100"},     // GB100
    {0x1a2, G::Fsp, "gb102"},     // GB102
    {0x1b2, G::Fsp, "gb202"},     // GB202
    {0x1b3, G::Fsp, "gb203"},     // GB203
    {0x1b5, G::Fsp, "gb205"},     // GB205
    {0x1b6, G::Fsp, "gb206"},     // GB206
    {0x1b7, G::Fsp, "gb207"},     // GB207
};

constexpr bool is_tegra(uint32_t chipset) { return chipset == 0x0ea || chipset == 0x12b || chipset == 0x13b; }
constexpr bool is_hopper_or_later(uint32_t chipset) { return chipset == 0x180 || chipset >= 0x1a0; }

}  // namespace

bool nv_falcon_chip(uint32_t chipset, NvFalconChip* out) {
  if (!out) [[unlikely]] return false;
  const ChipRow* row = nullptr;
  for (const ChipRow& candidate : kChips) {
    if (candidate.chipset == chipset) {
      row = &candidate;
      break;
    }
  }
  if (!row) return false;   // (an unknown chipset is an ordinary answer: pre-G98 parts have no falcons)
  NvFalconChip chip;
  chip.chipset = chipset;
  chip.name = row->name;
  chip.generation = row->generation;
  chip.version0 = chipset < 0x0a3 || chipset == 0x0aa || chipset == 0x0ac;
  chip.tegra = is_tegra(chipset);
  // GT215-class PMU: the GT21x parts and MCP89, whose PMU and clocks are GT215-style (NV50Tesla.md chip table).
  chip.gt215_pmu = chipset == 0x0a3 || chipset == 0x0a5 || chipset == 0x0a8 || chipset == 0x0af;
  chip.ga100_or_later = chipset >= 0x170;
  chip.ga102_or_later = chipset >= 0x172;
  chip.has_pmu = !chip.version0 && chipset != 0x0d7;
  if (chip.gt215_pmu || (chipset >= 0x0c0 && chipset <= 0x0cf)) {
    chip.pmu_ticks_per_us = 203;
  } else if (chipset == 0x0d9 || (chipset >= 0x0e4 && chipset <= 0x118 && chipset != 0x0ea)) {
    chip.pmu_ticks_per_us = 324;
  }
  *out = chip;
  return true;
}

NvFalconStatus nv_falcon_config(const NvFalconChip& chip, NvFalconEngine engine, const NvFalconEngineSpec& spec, NvFalconConfig* out) {
  if (!out || chip.chipset == 0) [[unlikely]] return NvFalconStatus::BadArgument;
  const uint32_t c = chip.chipset;
  const bool fermi_kepler = c >= 0x0c0 && c < 0x117;     // GF100..GK1xx: the PMC map of section 4
  const bool video_era = c < 0x117 && c != 0x0ea;         // G98..GK1xx dGPUs: MSVLD/MSPDEC/MSPPP falcons
  const bool turing_or_later = c >= 0x162;
  NvFalconConfig config;
  config.engine = engine;
  config.version0 = chip.version0;
  config.retrigger = chip.ga100_or_later;
  // GA102 and later falcon cores: reset preparation, falcon core select, HWCFG2 scrubbing (7.1).
  const bool ga102 = chip.ga102_or_later;

  switch (engine) {
    case NvFalconEngine::Pmu: {
      // The PMU is "hidden behind GSP-RM when that runs": from GA100 on the host never touches it (16, "GSP-RM in use").
      if (!chip.has_pmu || chip.ga100_or_later) return NvFalconStatus::Unsupported;
      config.name = "pmu";
      config.base = reg::kBasePmuGt215;
      config.fbif = reg::kPmuFbifTranscfgBase;
      config.debug_register = reg::kBasePmuGt215 + reg::kPmuScpctlStat;
      config.pmu_bind = true;
      if (chip.gt215_pmu) {
        config.reset_register = reg::kGt215PmuReset;           // 0x022210 bit 0 (4, 7.7)
        config.pmc_interrupt = 0x00040000;
        config.scrub = NvFalconScrub::Legacy;
      } else if (c < 0x120 || c == 0x0ea) {
        config.pmc_enable = 0x00002000;                         // PMC_ENABLE bit 13 (4, 7.7)
        config.pmc_interrupt = 0x01000000;
        config.scrub = NvFalconScrub::Legacy;
      } else if (c <= 0x130 || c == 0x13b) {
        // GM200, GM204, GM206, GM20B, GP100, GP10B: PMC reset, the ICD bind-state read (7.2).
        config.pmc_enable = 0x00002000;
        config.pmc_interrupt = c <= 0x130 ? 0x01000000u : 0u;   // the document gives the bit for GF100..GP100
        config.scrub = NvFalconScrub::Dmactl;
        config.bind_state = NvFalconBindState::Icd;
      } else {
        // GP102..TU1xx: the falcon's own engine reset, the generic bind-state register (status file: facts settled from nouveau).
        config.engine_reset = true;
        config.pmc_enable = spec.enable_mask;
        config.scrub = NvFalconScrub::Dmactl;
      }
      break;
    }
    case NvFalconEngine::Sec: {
      if (!(c == 0x098 || c == 0x0aa || c == 0x0ac)) return NvFalconStatus::Unsupported;   // G98, MCP77, MCP79 (the VP3 generation)
      config.name = "sec";
      config.base = reg::kBaseSecG98;
      config.secret_v0 = chip.version0;       // the only version-0 falcon with a secret key (1)
      config.scrub = NvFalconScrub::None;
      config.pmc_enable = spec.enable_mask;   // (the document's PMC map has no SEC bit)
      break;
    }
    case NvFalconEngine::Sec2: {
      if (c < 0x132 || c == 0x13b || is_hopper_or_later(c)) return NvFalconStatus::Unsupported;
      config.name = "sec2";
      config.emem = true;
      config.engine_reset = true;
      config.pmc_enable = spec.enable_mask;
      config.bind_interrupt = true;
      config.scrub = ga102 ? NvFalconScrub::Hwcfg2 : NvFalconScrub::Dmactl;
      if (!turing_or_later) {
        if (spec.ptop_base == 0) [[unlikely]] return NvFalconStatus::BadArgument;   // GP102..GV100: the base comes from PTOP (1)
        config.base = spec.ptop_base;
      } else {
        config.base = reg::kBaseSec2Tu102;      // PTOP reports a stale base from TU102 on (16)
        config.falcon2 = reg::kBaseSec2Tu102Falcon2;
        config.riscv = true;
        config.riscv_ga102_layout = ga102;
      }
      config.debug_register = config.base + 0x408;
      config.reset_prep = ga102;
      config.core_select = ga102;
      break;
    }
    case NvFalconEngine::Gsp: {
      if (c < 0x140 || is_hopper_or_later(c)) {
        // GH100+ GSP exists (0x110000) but is booted by FSP; the host only speaks to FSP (13.4).
        return NvFalconStatus::Unsupported;
      }
      config.name = "gsp";
      config.base = reg::kBaseGspGv100;
      config.falcon2 = reg::kBaseGspGv100Falcon2;
      config.engine_reset = true;
      config.bind_interrupt = true;
      config.scrub = ga102 ? NvFalconScrub::Hwcfg2 : NvFalconScrub::Dmactl;
      config.riscv = turing_or_later;
      config.riscv_ga102_layout = ga102;
      config.reset_prep = ga102;
      config.core_select = ga102;
      break;
    }
    case NvFalconEngine::Fsp: {
      if (!is_hopper_or_later(c)) return NvFalconStatus::Unsupported;
      config.name = "fsp";
      config.base = reg::kBaseFspGh100;
      config.falcon2 = reg::kBaseFspGh100Falcon2;
      config.emem = true;
      config.scrub = NvFalconScrub::None;     // the host never resets or loads FSP (13.4)
      break;
    }
    case NvFalconEngine::Nvdec: {
      if (c < 0x117 || c == 0x12b || c == 0x13b || chip.generation == G::GspRmOnly || chip.generation == G::Fsp) return NvFalconStatus::Unsupported;
      config.name = "nvdec";
      config.pmc_enable = spec.enable_mask;
      if (!ga102) {
        if (spec.ptop_base == 0) [[unlikely]] return NvFalconStatus::BadArgument;   // GM107..TU1xx: from PTOP
        config.base = spec.ptop_base;
        config.debug_register = spec.ptop_base + 0xd00;
        config.scrub = NvFalconScrub::Dmactl;
        config.riscv = turing_or_later;
      } else {
        config.base = reg::kBaseNvdec0Ga102;
        config.falcon2 = reg::kBaseNvdec0Ga102Falcon2;
        config.scrub = NvFalconScrub::Hwcfg2;
        config.reset_prep = true;
        config.core_select = true;
        config.riscv = true;
        config.riscv_ga102_layout = true;
      }
      break;
    }
    case NvFalconEngine::Msvld:
    case NvFalconEngine::Mspdec:
    case NvFalconEngine::Msppp: {
      if (!video_era || c == 0x0d7) return NvFalconStatus::Unsupported;   // G98..GK1xx (GF117 is a mobile part without them)
      static constexpr uint32_t kBase[3] = {reg::kBaseMsvldG98, reg::kBaseMspdecG98, reg::kBaseMspppG98};
      static constexpr uint32_t kPmcFermi[3] = {1u << 15, 1u << 17, 1u << 1};
      static constexpr uint32_t kPmcTesla[3] = {0x04008000, 0x01020000, 0x00400002};
      static constexpr uint32_t kIntr[3] = {0x00008000, 0x00020000, 0x00000001};
      static constexpr const char* kName[3] = {"msvld", "mspdec", "msppp"};
      const uint32_t i = engine == NvFalconEngine::Msvld ? 0 : engine == NvFalconEngine::Mspdec ? 1 : 2;
      config.name = kName[i];
      config.base = kBase[i];
      config.pmc_enable = fermi_kepler ? kPmcFermi[i] : kPmcTesla[i];
      config.pmc_interrupt = kIntr[i];
      config.scrub = NvFalconScrub::None;
      break;
    }
    case NvFalconEngine::Ce: {
      // GT215..GF1xx copy engines (13.3); from GK104 on they are not falcons. GT215-class CE is disabled on MCP89 (0xaf).
      if (c < 0x0a3 || c == 0x0aa || c == 0x0ac || c == 0x0af || c >= 0x0e0) return NvFalconStatus::Unsupported;
      if (spec.instance > 1 || (c < 0x0c0 && spec.instance != 0)) [[unlikely]] return NvFalconStatus::BadArgument;
      config.name = spec.instance == 0 ? "ce0" : "ce1";
      config.base = reg::kBaseCeGt215 + reg::kBaseCeStride * spec.instance;
      config.instance = spec.instance;
      if (c < 0x0c0) {
        config.pmc_enable = 0x00802000;
        config.pmc_interrupt = 0x00400000;
      } else {
        config.pmc_enable = spec.instance == 0 ? (1u << 6) : (1u << 7);
        config.pmc_interrupt = spec.instance == 0 ? 0x00000020u : 0x00000040u;
      }
      config.scrub = NvFalconScrub::None;
      break;
    }
    case NvFalconEngine::Fecs:
    case NvFalconEngine::Gpccs: {
      if (c < 0x0c0) return NvFalconStatus::Unsupported;   // GF100 and later
      const bool fecs = engine == NvFalconEngine::Fecs;
      config.name = fecs ? "fecs" : "gpccs";
      config.base = fecs ? reg::kBaseFecsGf100 : reg::kBaseGpccsGf100;
      config.scrub = NvFalconScrub::None;     // FECS/GPCCS are reset through 0x409614 / 0x41a610 (8.11), not through 7.1
      break;
    }
  }
  *out = config;
  return NvFalconStatus::Ok;
}

}  // namespace hardware::nv_falcon
