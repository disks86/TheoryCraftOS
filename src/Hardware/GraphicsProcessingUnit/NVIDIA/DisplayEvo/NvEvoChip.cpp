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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {
namespace {

using D = NvEvoDisplayImpl;
using I = NvEvoI2cImpl;
using G = NvEvoGpioImpl;

// Table 1.1: chipset ranges (inclusive) to the display, I2C and GPIO implementations.
struct ChipRow {
  uint16_t first, last;
  D display;
  I i2c;
  G gpio;
};

static constexpr ChipRow kChips[] = {
    {0x04, 0x05, D::Nv04, I::Nv04, G::None},
    {0x10, 0x4b, D::Nv04, I::Nv04, G::Nv10},
    {0x4c, 0x4c, D::Nv04, I::Nv04, G::Nv10},   // C61
    {0x4e, 0x4e, D::Nv04, I::Nv4e, G::Nv10},   // C51
    {0x50, 0x50, D::Nv50, I::Nv50, G::Nv50},
    {0x63, 0x63, D::Nv04, I::Nv04, G::Nv10},   // C73
    {0x67, 0x68, D::Nv04, I::Nv04, G::Nv10},   // C67, C68
    {0x84, 0x84, D::G84, I::Nv50, G::Nv50},
    {0x86, 0x86, D::G84, I::Nv50, G::Nv50},
    {0x92, 0x92, D::G84, I::Nv50, G::Nv50},
    {0x94, 0x94, D::G94, I::G94, G::G94},
    {0x96, 0x96, D::G94, I::G94, G::G94},
    {0x98, 0x98, D::G94, I::G94, G::G94},
    {0xa0, 0xa0, D::Gt200, I::Nv50, G::G94},
    {0xa3, 0xa3, D::Gt215, I::G94, G::G94},
    {0xa5, 0xa5, D::Gt215, I::G94, G::G94},
    {0xa8, 0xa8, D::Gt215, I::G94, G::G94},
    {0xaa, 0xaa, D::Mcp77, I::G94, G::G94},
    {0xac, 0xac, D::Mcp77, I::G94, G::G94},
    {0xaf, 0xaf, D::Mcp89, I::G94, G::G94},
    {0xc0, 0xc1, D::Gt215, I::G94, G::G94},    // GF100 to GF116 keep the EVO1 display
    {0xc3, 0xc4, D::Gt215, I::G94, G::G94},
    {0xc8, 0xc8, D::Gt215, I::G94, G::G94},
    {0xce, 0xcf, D::Gt215, I::G94, G::G94},
    {0xd7, 0xd7, D::Gf119, I::Gf117, G::Gf119},
    {0xd9, 0xd9, D::Gf119, I::Gf119, G::Gf119},
    {0xe4, 0xe4, D::Gk104, I::Gk104, G::Gk104},
    {0xe6, 0xe7, D::Gk104, I::Gk104, G::Gk104},
    {0xf0, 0xf1, D::Gk110, I::Gk110, G::Gk104},
    {0x106, 0x106, D::Gk110, I::Gk110, G::Gk104},
    {0x108, 0x108, D::Gk110, I::Gk110, G::Gk104},
    {0x117, 0x118, D::Gm107, I::Gk110, G::Gk104},
    {0x120, 0x120, D::Gm200, I::Gm200, G::Gk104},
    {0x124, 0x124, D::Gm200, I::Gm200, G::Gk104},
    {0x126, 0x126, D::Gm200, I::Gm200, G::Gk104},
    {0x130, 0x130, D::Gp100, I::Gm200, G::Gk104},
    {0x132, 0x13b, D::Gp102, I::Gm200, G::Gk104},
    {0x140, 0x140, D::Gv100, I::Gm200, G::Gk104},
    {0x162, 0x168, D::Tu102, I::Gm200, G::Gk104},
    {0x170, 0x170, D::None, I::None, G::None},  // GA100: compute only
    {0x172, 0x177, D::Ga102, I::Gm200, G::Ga102},
    {0x192, 0x197, D::Ad102, I::None, G::None},   // GSP-RM only: I2C and GPIO are GSP-RM's
    {0x1a2, 0x1a7, D::Gb202, I::None, G::None},
};

// Table 1.2 rows, per display implementation.
struct ClassRow {
  D display;
  NvEvoClasses classes;
  NvEvoHeadLayout layout;
};

static constexpr ClassRow kClasses[] = {
    {D::Nv50, {0x5070, 0x507d, 0x507c, 0x507e, 0x507b, 0x507a, 0}, NvEvoHeadLayout::L507d},
    {D::G84, {0x8270, 0x827d, 0x827c, 0x827e, 0x827b, 0x827a, 0}, NvEvoHeadLayout::L827d},
    {D::Gt200, {0x8370, 0x837d, 0x837c, 0x837e, 0x827b, 0x827a, 0}, NvEvoHeadLayout::L827d},
    {D::G94, {0x8870, 0x887d, 0x837c, 0x837e, 0x827b, 0x827a, 0}, NvEvoHeadLayout::L827d},
    {D::Mcp77, {0x8870, 0x887d, 0x837c, 0x837e, 0x827b, 0x827a, 0}, NvEvoHeadLayout::L827d},
    {D::Gt215, {0x8570, 0x857d, 0x857c, 0x857e, 0x857b, 0x857a, 0}, NvEvoHeadLayout::L827d},
    {D::Mcp89, {0x8570, 0x857d, 0x857c, 0x857e, 0x857b, 0x857a, 0}, NvEvoHeadLayout::L827d},
    {D::Gf119, {0x9070, 0x907d, 0x907c, 0x907e, 0x907b, 0x907a, 0}, NvEvoHeadLayout::L907d},
    {D::Gk104, {0x9170, 0x917d, 0x917c, 0x917e, 0x917b, 0x917a, 0}, NvEvoHeadLayout::L917d},
    {D::Gk110, {0x9270, 0x927d, 0x927c, 0x917e, 0x917b, 0x917a, 0}, NvEvoHeadLayout::L917d},
    {D::Gm107, {0x9470, 0x947d, 0x927c, 0x917e, 0x917b, 0x917a, 0}, NvEvoHeadLayout::L917d},
    {D::Gm200, {0x9570, 0x957d, 0x927c, 0x917e, 0x917b, 0x917a, 0}, NvEvoHeadLayout::L917d},
    {D::Gp100, {0x9770, 0x977d, 0x927c, 0x917e, 0x917b, 0x917a, 0}, NvEvoHeadLayout::L917d},
    {D::Gp102, {0x9870, 0x987d, 0x927c, 0x917e, 0x917b, 0x917a, 0}, NvEvoHeadLayout::L917d},
    {D::Gv100, {0xc370, 0xc37d, 0, 0xc37e, 0xc37b, 0xc37a, 0xc373}, NvEvoHeadLayout::Lc37d},
    {D::Tu102, {0xc570, 0xc57d, 0, 0xc57e, 0xc57b, 0xc57a, 0xc573}, NvEvoHeadLayout::Lc57d},
    {D::Ga102, {0xc670, 0xc67d, 0, 0xc67e, 0xc67b, 0xc67a, 0xc673}, NvEvoHeadLayout::Lc57d},
    {D::Ad102, {0xc770, 0xc77d, 0, 0xc67e, 0xc67b, 0xc67a, 0xc373}, NvEvoHeadLayout::Lc57d},   // 1.2: GA102 channels, GV100_DISP_CAPS
    {D::Gb202, {0xca70, 0xca7d, 0, 0xca7e, 0xca7b, 0xca7a, 0xca73}, NvEvoHeadLayout::Lca7d},
};

NvEvoFamily family_of(D display) {
  if (display == D::None) return NvEvoFamily::None;
  if (display == D::Nv04) return NvEvoFamily::Nv04;
  if (display < D::Gf119) return NvEvoFamily::Evo1;
  if (display < D::Gv100) return NvEvoFamily::Evo2;
  return NvEvoFamily::NvDisplay;
}

}  // namespace

Optional<NvEvoChip> nv_evo_identify(uint32_t boot0) {
  if (boot0 == 0xffffffffu) [[unlikely]] return {};
  return nv_evo_identify_chipset(nv_evo_chipset(boot0));
}

Optional<NvEvoChip> nv_evo_identify_chipset(uint32_t chipset) {
  const ChipRow* row = nullptr;
  for (const ChipRow& r : kChips) {
    if (chipset >= r.first && chipset <= r.last) {
      row = &r;
      break;
    }
  }
  if (!row) [[unlikely]] return {};

  NvEvoChip chip;
  chip.chipset = chipset;
  chip.display = row->display;
  chip.i2c = row->i2c;
  chip.gpio = row->gpio;
  chip.family = family_of(row->display);
  for (const ClassRow& c : kClasses) {
    if (c.display == row->display) {
      chip.classes = c.classes;
      chip.head_layout = c.layout;
      break;
    }
  }

  const D d = row->display;
  chip.gsp = d >= D::Ad102 ? NvEvoGsp::Required : (d == D::Tu102 || d == D::Ga102) ? NvEvoGsp::Optional : NvEvoGsp::Never;
  chip.push_format = d == D::Gb202 ? NvEvoPushFormat::Nvd16 : d >= D::Gv100 ? NvEvoPushFormat::Nvd14 : NvEvoPushFormat::Evo;
  chip.push_tail_bug = chip.family == NvEvoFamily::Evo1 || chip.family == NvEvoFamily::Evo2;
  chip.has_ctxdma = d >= D::Nv50 && d != D::Gb202;
  chip.gp102_push_registers = d == D::Gp102;
  chip.has_hdmi = d >= D::G84;
  chip.has_dp = d >= D::G94 && d != D::Gt200;   // GT200 keeps the NV50 I2C and has no AUX (1.1)
  // HDA (12.9): GT215, MCP89 and GF119 on; GF100 to GF116 use the gt215 display and have it too.
  chip.has_hda = d == D::Gt215 || d == D::Mcp89 || d >= D::Gf119;
  // TPS3 from GF119 (chipset 0xd0), TPS4 from Maxwell (0x110), 12.7.4 step 1 and section 16.
  chip.tps3 = chipset >= 0xd0 && chip.has_dp;
  chip.tps4 = chipset >= 0x110 && chip.has_dp;

  // DP lane map (12.7.1): G94, GT215, GF119, GK104 2,1,0,3; MCP89 3,2,1,0; GM107 and later identity.
  if (d == D::Mcp89) {
    const uint8_t map[4] = {3, 2, 1, 0};
    for (uint32_t l = 0; l < 4; ++l) chip.dp_lane_map[l] = map[l];
  } else if (d >= D::G94 && d < D::Gm107) {
    const uint8_t map[4] = {2, 1, 0, 3};
    for (uint32_t l = 0; l < 4; ++l) chip.dp_lane_map[l] = map[l];
  }

  // PIOR method slots (12.14.1): 3 on EVO1, 4 on GF119 to GV100, none from TU10x.
  chip.max_piors = chip.family == NvEvoFamily::Evo1 ? 3 : (chip.family == NvEvoFamily::Evo2 || d == D::Gv100) ? 4 : 0;
  return chip;
}

NvEvoStatus nv_evo_read_resources(driver::IRegisterSpace& bar0, const NvEvoChip& chip, NvEvoResources& out) {
  out = NvEvoResources{};
  switch (chip.family) {
    case NvEvoFamily::Evo1: {
      const uint32_t caps = bar0.read32(evo1::kCaps);
      if (caps == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
      out.heads = 2;
      out.head_mask = 0x3;
      out.dac_mask = (caps >> 20) & 0x7u;
      out.sor_mask = (caps >> 24) & (nv_evo_evo1_sors(chip) == 4 ? 0xfu : 0x3u);
      out.pior_mask = (caps >> 28) & 0x7u;
      return NvEvoStatus::Ok;
    }
    case NvEvoFamily::Evo2: {
      const uint32_t caps = bar0.read32(evo2::kCaps);
      const uint32_t heads = bar0.read32(evo2::kHeadCount);
      if (caps == 0xffffffffu || heads == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
      out.head_mask = caps & 0xfu;
      out.dac_mask = (caps >> 4) & 0xfu;
      out.sor_mask = (caps >> 8) & 0xffu;
      out.heads = heads & 0xfu;
      return NvEvoStatus::Ok;
    }
    case NvEvoFamily::NvDisplay: {
      const uint32_t sys = bar0.read32(nvd::kHeadSorMask);
      const uint32_t windows = bar0.read32(nvd::kWindowMask);
      const uint32_t counts = bar0.read32(nvd::kCounts);
      if (sys == 0xffffffffu || counts == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
      out.head_mask = sys & 0xffu;
      out.sor_mask = (sys >> 8) & 0xffu;
      out.window_mask = windows;
      out.heads = counts & 0xfu;
      out.sors = (counts >> 8) & 0xfu;
      out.windows = (counts >> 20) & 0x3fu;
      return NvEvoStatus::Ok;
    }
    case NvEvoFamily::Nv04:
    case NvEvoFamily::None:
      break;
  }
  return NvEvoStatus::Unsupported;
}

NvEvoResources nv_evo_nv04_resources(uint32_t heads) {
  NvEvoResources out;
  out.heads = heads;
  out.head_mask = heads >= 2 ? 0x3u : 0x1u;
  out.dac_mask = out.head_mask;   // 1.3: one DAC per head
  return out;
}

NvEvoStatus nv_evo_channel(const NvEvoChip& chip, NvEvoChannelKind kind, uint32_t index, NvEvoChannelId& out) {
  out = NvEvoChannelId{kind, index, 0, 0};
  using K = NvEvoChannelKind;
  if (kind == K::Core) {
    if (index != 0 || chip.family == NvEvoFamily::Nv04 || chip.family == NvEvoFamily::None) [[unlikely]] return NvEvoStatus::BadArgument;
    return NvEvoStatus::Ok;
  }
  switch (chip.family) {
    case NvEvoFamily::Evo1: {
      if (index >= 2) [[unlikely]] return NvEvoStatus::BadArgument;
      uint32_t base;
      switch (kind) {
        case K::Base: base = 1; break;
        case K::Overlay: base = 3; break;
        case K::OverlayImm: base = 5; break;
        case K::Cursor: base = 7; break;
        default: return NvEvoStatus::BadArgument;
      }
      out.ctrl = out.user = base + index;
      return NvEvoStatus::Ok;
    }
    case NvEvoFamily::Evo2: {
      if (index >= 4) [[unlikely]] return NvEvoStatus::BadArgument;
      const bool gp102 = chip.gp102_push_registers;
      switch (kind) {
        case K::Base: out.ctrl = out.user = 1 + index; break;
        case K::Overlay: out.ctrl = out.user = 5 + index; break;
        case K::OverlayImm: out.ctrl = 9 + index, out.user = (gp102 ? 13 : 9) + index; break;
        case K::Cursor: out.ctrl = 13 + index, out.user = (gp102 ? 17 : 13) + index; break;
        default: return NvEvoStatus::BadArgument;
      }
      return NvEvoStatus::Ok;
    }
    case NvEvoFamily::NvDisplay: {
      switch (kind) {
        case K::Window:
          if (index >= 32) [[unlikely]] return NvEvoStatus::BadArgument;
          out.ctrl = out.user = 1 + index;
          return NvEvoStatus::Ok;
        case K::WindowImm:
          if (index >= 32) [[unlikely]] return NvEvoStatus::BadArgument;
          out.ctrl = out.user = 33 + index;
          return NvEvoStatus::Ok;
        case K::Cursor:
          if (index >= 8) [[unlikely]] return NvEvoStatus::BadArgument;
          out.ctrl = out.user = 73 + index;
          return NvEvoStatus::Ok;
        default: return NvEvoStatus::BadArgument;
      }
    }
    case NvEvoFamily::Nv04:
    case NvEvoFamily::None:
      break;
  }
  return NvEvoStatus::BadArgument;
}

NvEvoUserArea nv_evo_user_area(const NvEvoChip& chip, const NvEvoChannelId& channel) {
  if (chip.family != NvEvoFamily::NvDisplay) return {0x640000u + channel.user * 0x1000u, 0x1000u};
  if (channel.user == 0) return {0x680000u, 0x10000u};
  return {0x690000u + (channel.user - 1) * 0x1000u, 0x1000u};
}

const char* nv_evo_display_name(NvEvoDisplayImpl display) {
  static constexpr const char* kNames[] = {"none", "nv04", "nv50", "g84", "g94", "gt200", "gt215", "mcp77", "mcp89", "gf119", "gk104",
                                           "gk110", "gm107", "gm200", "gp100", "gp102", "gv100", "tu102", "ga102", "ad102", "gb202"};
  const uint32_t i = static_cast<uint32_t>(display);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

}  // namespace hardware::nv_evo
