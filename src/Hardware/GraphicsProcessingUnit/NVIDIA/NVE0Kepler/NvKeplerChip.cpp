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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"

namespace hardware::nv_kepler {
namespace {

// The PRIV workaround values of 15.4 step 7, per GK104-family die.
constexpr uint8_t kPrivGk104[] = {0x04, 0x06, 0x0c, 0x0e};
constexpr uint8_t kPrivGk106[] = {0x02, 0x04, 0x0a};
constexpr uint8_t kPrivGk107[] = {0x02};

constexpr NvKeplerGrPacks packs_gk104() {
  NvKeplerGrPacks p;
  p.init = kGk104GrInit;
  p.blcg = kGk104GrBlcg;
  p.fb_blcg = kGk104FbBlcg;
  p.hub = kGk104CtxHub;
  p.gpc_0 = kGk104CtxGpc0;
  p.zcull = kGk104CtxZcull;
  p.gpc_1 = kGk104CtxGpc1;
  p.tpc = kGk104CtxTpc;
  p.ppc = kGk104CtxPpc;
  p.icmd = kGk104CtxIcmd;
  p.mthd = kGk104CtxMthd;
  return p;
}

constexpr NvKeplerGrPacks packs_gk110() {
  NvKeplerGrPacks p;
  p.init = kGk110GrInit;
  p.blcg = kGk110GrBlcg;
  p.fb_blcg = kGk110FbBlcg;
  p.hub = kGk110CtxHub;
  p.gpc_0 = kGk110CtxGpc0;
  p.zcull = kGk110CtxZcull;
  p.gpc_1 = kGk110CtxGpc1;
  p.tpc = kGk110CtxTpc;
  p.ppc = kGk110CtxPpc;
  p.icmd = kGk110CtxIcmd;
  p.mthd = kGk110CtxMthd;
  return p;
}

// GK110B: its own init and context lists, no PGRAPH BLCG list, the GK110 FB BLCG list (15.5).
constexpr NvKeplerGrPacks packs_gk110b() {
  NvKeplerGrPacks p;
  p.init = kGk110bGrInit;
  p.fb_blcg = kGk110FbBlcg;
  p.hub = kGk110bCtxHub;
  p.gpc_0 = kGk110bCtxGpc0;
  p.zcull = kGk110bCtxZcull;
  p.gpc_1 = kGk110bCtxGpc1;
  p.tpc = kGk110bCtxTpc;
  p.ppc = kGk110bCtxPpc;
  p.icmd = kGk110bCtxIcmd;
  p.mthd = kGk110bCtxMthd;
  return p;
}

// GK208/GK208B: no PGRAPH BLCG list, the GK110 FB BLCG list (15.5).
constexpr NvKeplerGrPacks packs_gk208() {
  NvKeplerGrPacks p;
  p.init = kGk208GrInit;
  p.fb_blcg = kGk110FbBlcg;
  p.hub = kGk208CtxHub;
  p.gpc_0 = kGk208CtxGpc0;
  p.zcull = kGk208CtxZcull;
  p.gpc_1 = kGk208CtxGpc1;
  p.tpc = kGk208CtxTpc;
  p.ppc = kGk208CtxPpc;
  p.icmd = kGk208CtxIcmd;
  p.mthd = kGk208CtxMthd;
  return p;
}

NvKeplerChip gk104_family(uint16_t chipset, NvKeplerDie die, const char* name, const char* family, const char* prefix,
                          ArrayView<const uint8_t> priv) {
  NvKeplerChip c;
  c.chipset = chipset;
  c.die = die;
  c.name = name;
  c.family = family;
  c.firmware_prefix = prefix;
  c.gr = NvKeplerGr::Gk104;
  c.fifo = NvKeplerFifo::Gk104;
  c.pmu = NvKeplerPmu::Gk104;
  c.classes.threed = 0xa097;
  c.classes.compute = 0xa0c0;
  c.classes.inline_to_memory = 0xa040;
  c.classes.gpfifo = 0xa06f;
  c.classes.display = 0x9170;
  c.classes.display_core = 0x917d;
  c.classes.display_base = 0x917c;
  c.channels = 4096;
  c.channel_mask = 0xfff;
  c.mc_unk260 = true;
  c.ppc_per_gpc = 1;
  c.bundle_token_limit = 0x600;
  c.bundle_min_gpm_fifo_depth = 0x180;
  c.fecs_exception_config = 0x000f0001;
  c.fecs_exception_config_fuc = 0x000f0001;
  c.fecs_exception_gk104 = true;
  c.sm_tweak = NvKeplerSmTweak::SetBit12;
  c.sm_419f78_clear = 0x9;
  c.sm_version = 30;
  c.spa_version = 0x300;
  c.priv_workaround = priv;
  c.packs = packs_gk104();
  return c;
}

// What GK110, GK110B and GK208 share: KEPLER_B, TSGs, the GK110 display and FB blocks, SM 3.5.
NvKeplerChip gk110_family(uint16_t chipset, NvKeplerDie die, const char* name, const char* family, const char* prefix) {
  NvKeplerChip c;
  c.chipset = chipset;
  c.die = die;
  c.name = name;
  c.family = family;
  c.firmware_prefix = prefix;
  c.classes.threed = 0xa197;
  c.classes.compute = 0xa1c0;
  c.classes.inline_to_memory = 0xa140;
  c.classes.gpfifo = 0xa16f;
  c.classes.channel_group = 0xa06c;
  c.classes.display = 0x9270;
  c.classes.display_core = 0x927d;
  c.classes.display_base = 0x927c;
  c.channels = 4096;
  c.channel_mask = 0xfff;
  c.tsg = true;
  c.mc_unk260 = true;
  c.i2c_auto_dpcd = true;
  c.gk110_fb = true;
  c.ppc_per_gpc = 2;
  c.bundle_min_gpm_fifo_depth = 0x180;
  c.fecs_exception_config = 0x000e0000;
  c.fecs_exception_config_fuc = 0x000e0001;
  c.sm_tweak = NvKeplerSmTweak::PulseBits12To15;
  c.golden_419eb0_bit12 = true;
  c.sm_419f78_clear = 0x8;
  c.sm_version = 35;
  c.spa_version = 0x400;
  c.cwd_ref_counters = true;
  return c;
}

}  // namespace

bool nv_kepler_describe(uint16_t chipset, NvKeplerChip* out) {
  if (!out) [[unlikely]] return false;
  NvKeplerChip c;
  switch (chipset) {
    case 0x0e4:
      c = gk104_family(chipset, NvKeplerDie::Gk104, "GK104", "NVE4", "nve4", kPrivGk104);
      break;
    case 0x0e6:
      c = gk104_family(chipset, NvKeplerDie::Gk106, "GK106", "NVE6", "nve6", kPrivGk106);
      break;
    case 0x0e7:
      c = gk104_family(chipset, NvKeplerDie::Gk107, "GK107", "NVE7", "nve7", kPrivGk107);
      break;
    case 0x0f0:
      c = gk110_family(chipset, NvKeplerDie::Gk110, "GK110", "NVF0", "nvf0");
      c.gr = NvKeplerGr::Gk110;
      c.fifo = NvKeplerFifo::Gk110;
      c.pmu = NvKeplerPmu::Gk110;
      c.bundle_token_limit = 0x7c0;
      c.packs = packs_gk110();
      break;
    case 0x0f1:
      c = gk110_family(chipset, NvKeplerDie::Gk110b, "GK110B", "NVF1", "nvf1");
      c.gr = NvKeplerGr::Gk110b;
      c.fifo = NvKeplerFifo::Gk110;
      c.pmu = NvKeplerPmu::Gk110;
      c.bundle_token_limit = 0x600;
      c.packs = packs_gk110b();
      break;
    case 0x106:
    case 0x108:
      c = gk110_family(chipset, chipset == 0x106 ? NvKeplerDie::Gk208b : NvKeplerDie::Gk208, chipset == 0x106 ? "GK208B" : "GK208",
                       chipset == 0x106 ? "NV106" : "NV108", chipset == 0x106 ? "nv106" : "nv108");
      // GK208: the GPFIFO_A channel class with TSG runlist entries, 1024 channels, the GK20A MC without MC_UNK260, one PPC per GPC,
      // its own GR lists and bundle limits, the PBDMA TIMEOUT write, no 0x419eb4 tweak and no 0x419eb0 golden bit (table 1.1, 7.5, 11.2,
      // 11.5, 16).
      c.classes.gpfifo = 0xa06f;
      c.channels = 1024;
      c.channel_mask = 0x3ff;
      c.mc_gk20a = true;
      c.mc_unk260 = false;
      c.ppc_per_gpc = 1;
      c.gr = NvKeplerGr::Gk208;
      c.fifo = NvKeplerFifo::Gk208;
      c.pmu = NvKeplerPmu::Gk208;
      c.bundle_token_limit = 0x200;
      c.bundle_min_gpm_fifo_depth = 0xc2;
      c.sm_tweak = NvKeplerSmTweak::None;
      c.golden_419eb0_bit12 = false;
      c.pbdma_timeout_write = true;
      c.packs = packs_gk208();
      break;
    default:
      return false;   // GK20A (0x0ea) is the Tegra unit's; anything else is not a Kepler of table 1.1
  }
  *out = c;
  return true;
}

bool nv_kepler_identify(uint32_t boot0, NvKeplerChip* out) {
  if (!out || boot0 == 0xffffffffu) [[unlikely]] return false;
  const uint16_t chipset = nv_kepler_chipset(boot0);
  if (!nv_kepler_card_type(chipset)) [[unlikely]] return false;
  NvKeplerChip c;
  if (!nv_kepler_describe(chipset, &c)) [[unlikely]] return false;
  c.revision = static_cast<uint8_t>(boot0 & 0xff);
  *out = c;
  return true;
}

Optional<uint32_t> nv_kepler_crystal_khz(uint32_t strap) {
  if (strap == 0xffffffffu) [[unlikely]] return {};
  // Bits 0x00400040 select the crystal (1.2). A lookup by the two bits, bit 6 as bit 0 and bit 22 as bit 1.
  static constexpr uint32_t kCrystal[4] = {13500, 14318, 27000, 25000};
  const uint32_t index = ((strap >> 6) & 1u) | (((strap >> 22) & 1u) << 1);
  return kCrystal[index];
}

const char* nv_kepler_product_name(uint16_t device, uint16_t subsystem_vendor, uint16_t subsystem_device) {
  for (const NvKeplerPciSubsystem& s : kNvKeplerPciSubsystems) {
    if (s.device == device && s.subsystem_vendor == subsystem_vendor && s.subsystem_device == subsystem_device) return s.name;
  }
  for (const NvKeplerPciId& id : kNvKeplerPciIds) {
    if (id.device == device) return id.name;
  }
  return nullptr;
}

Optional<NvKeplerIdRange> nv_kepler_id_range(uint16_t device) {
  for (const NvKeplerPciId& id : kNvKeplerPciIds) {
    if (id.device == device) return id.range;
  }
  return {};
}

bool nv_kepler_range_matches(NvKeplerIdRange range, NvKeplerDie die) {
  switch (range) {
    case NvKeplerIdRange::Gk104: return die == NvKeplerDie::Gk104;
    case NvKeplerIdRange::Gk106: return die == NvKeplerDie::Gk106;
    case NvKeplerIdRange::Gk107: return die == NvKeplerDie::Gk107;
    case NvKeplerIdRange::Gk110: return die == NvKeplerDie::Gk110 || die == NvKeplerDie::Gk110b;
    case NvKeplerIdRange::Gk208: return die == NvKeplerDie::Gk208 || die == NvKeplerDie::Gk208b;
  }
  return false;
}

bool nv_kepler_firmware_name(const NvKeplerChip& chip, const char* name, bool chip_prefix, ArrayView<char> out) {
  if (!name || out.empty()) [[unlikely]] return false;
  uint64_t at = 0;
  auto append = [&](const char* text) {
    for (const char* p = text; *p; ++p) {
      if (at + 1 >= out.size()) return false;   // keep room for the terminator
      out[at++] = *p;
    }
    return true;
  };
  if (chip_prefix && (!chip.firmware_prefix || chip.firmware_prefix[0] == '\0')) [[unlikely]] {
    out[0] = '\0';
    return false;
  }
  bool ok = append("nouveau/");
  if (ok && chip_prefix) ok = append(chip.firmware_prefix) && append("_");
  ok = ok && append(name);
  if (!ok) [[unlikely]] {
    out[0] = '\0';
    return false;
  }
  out[at] = '\0';
  return true;
}

}  // namespace hardware::nv_kepler
