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

// What display engine a chip has (docs/Hardware/Nvidia/DisplayEvo.md section 1): the display, I2C and GPIO implementations by chipset
// number (1.1), the channel classes (1.2), the resource counts (1.3), and the per-generation facts the rest of the unit branches on (push
// buffer format, RAMHT size, channel numbering, user areas, DP lane map, PIORs, HDA). Pure tables and arithmetic: no register is touched
// except by nv_evo_read_resources(), which reads the count registers of 1.3.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_evo {

// Display implementations of table 1.1, in order: a later one inherits from the earlier unless the document says otherwise.
enum class NvEvoDisplayImpl : uint8_t { None, Nv04, Nv50, G84, G94, Gt200, Gt215, Mcp77, Mcp89, Gf119, Gk104, Gk110, Gm107, Gm200, Gp100, Gp102, Gv100, Tu102, Ga102, Ad102, Gb202 };
enum class NvEvoI2cImpl : uint8_t { None, Nv04, Nv4e, Nv50, G94, Gf117, Gf119, Gk104, Gk110, Gm200 };
enum class NvEvoGpioImpl : uint8_t { None, Nv10, Nv50, G94, Gf119, Gk104, Ga102 };
// The register maps of section 5: NV04 CRTC (5.1 to 5.3), EVO1 (5.4), EVO2 (5.6), NVDisplay (5.7).
enum class NvEvoFamily : uint8_t { None, Nv04, Evo1, Evo2, NvDisplay };
// Whether GSP-RM may (TU10x, GA10x) or must (AD10x, GB20x) own the display (1.1, 3.3).
enum class NvEvoGsp : uint8_t { Never, Optional, Required };
// The head method layout the core class uses (second table of 1.2).
enum class NvEvoHeadLayout : uint8_t { None, L507d, L827d, L907d, L917d, Lc37d, Lc57d, Lca7d };
// The METHOD_OFFSET width of a push buffer header (10.1): bits 11:2 (EVO), 13:2 (c37x to c87x), 15:2 (c97x and GB202).
enum class NvEvoPushFormat : uint8_t { Evo, Nvd14, Nvd16 };

struct NvEvoClasses {
  uint16_t root = 0;
  uint16_t core = 0;
  uint16_t base = 0;          // EVO only; 0 on NVDisplay
  uint16_t overlay = 0;       // EVO overlay, NVDisplay window
  uint16_t overlay_imm = 0;   // EVO overlay-immediate, NVDisplay window-immediate
  uint16_t cursor = 0;
  uint16_t caps = 0;          // NVDisplay capability object (5.10); 0 on EVO
};

struct NvEvoChip {
  uint32_t chipset = 0;   // PMC_BOOT_0 bits 28:20
  NvEvoDisplayImpl display = NvEvoDisplayImpl::None;
  NvEvoI2cImpl i2c = NvEvoI2cImpl::None;
  NvEvoGpioImpl gpio = NvEvoGpioImpl::None;
  NvEvoFamily family = NvEvoFamily::None;
  NvEvoGsp gsp = NvEvoGsp::Never;
  NvEvoHeadLayout head_layout = NvEvoHeadLayout::None;
  NvEvoPushFormat push_format = NvEvoPushFormat::Evo;
  NvEvoClasses classes;
  uint8_t dp_lane_map[4] = {0, 1, 2, 3};   // logical lane to physical lane (12.7.1); only meaningful with has_dp
  uint8_t max_piors = 0;                   // PIOR method slots (12.14.1)
  bool has_dp = false;                     // DisplayPort and AUX (G94 on)
  bool has_hdmi = false;                   // HDMI infoframes (G84 on)
  bool has_hda = false;                    // HDA audio over HDMI/DP (GT215 on, 12.9)
  bool has_ctxdma = false;                 // ctxdma objects and a RAMHT (NV50 to AD10x; GB202 uses physical addresses, 6.5)
  bool push_tail_bug = false;              // the last 12 words of a push buffer are unusable (every class before GV100, 6.4)
  bool gp102_push_registers = false;       // channel push registers at 0x611494 and exception registers at 0x6111f0 (GP102 to GP10x)
  bool tps3 = false;                       // the source can send TPS3 (GF119 on, 16) and TPS4 (GM107 on)
  bool tps4 = false;
};

// Identifies the chip from PMC_BOOT_0. Empty for a chipset table 1.1 does not list (no display engine of this unit). GA100 is listed and
// has display None: the caller sees family None and drives no display.
[[nodiscard]] Optional<NvEvoChip> nv_evo_identify(uint32_t boot0);
[[nodiscard]] Optional<NvEvoChip> nv_evo_identify_chipset(uint32_t chipset);
constexpr uint32_t nv_evo_chipset(uint32_t boot0) { return (boot0 >> 20) & 0x1ffu; }

// NV04 head count (1.3): two heads on NV10-family and later chips, except the PCI device ID groups (id & 0x0ff0) 0x0100 (NV10),
// 0x0150 (NV15), 0x01a0 (nForce IGP) and 0x0200 (NV20).
constexpr uint32_t nv_evo_nv04_heads(uint32_t chipset, uint16_t pci_device_id) {
  if (chipset < 0x10) return 1;
  const uint16_t group = pci_device_id & 0x0ff0u;
  const bool single = group == 0x0100u || group == 0x0150u || group == 0x01a0u || group == 0x0200u;
  return single ? 1u : 2u;
}

// What exists (1.3): bit i of each mask = unit i present.
struct NvEvoResources {
  uint32_t head_mask = 0;
  uint32_t dac_mask = 0;
  uint32_t sor_mask = 0;
  uint32_t pior_mask = 0;
  uint32_t window_mask = 0;
  uint32_t heads = 0;     // the count register's number of heads (EVO2: 0x022448, NVDisplay: 0x610074 bits 3:0); EVO1: 2
  uint32_t sors = 0;      // NVDisplay: 0x610074 bits 11:8
  uint32_t windows = 0;   // NVDisplay: 0x610074 bits 25:20
};

// Reads the masks of 1.3. EVO1 reads 0x610184 (the copy made at init, 7.2 step 1), so call it after NvEvoEngine::init(). NV04 has no
// register for it: use nv_evo_nv04_resources(). DeviceLost when the count register reads all-ones.
[[nodiscard]] NvEvoStatus nv_evo_read_resources(driver::IRegisterSpace& bar0, const NvEvoChip& chip, NvEvoResources& out);
NvEvoResources nv_evo_nv04_resources(uint32_t heads);

// Channel kinds and their numbering (5.5).
enum class NvEvoChannelKind : uint8_t { Core, Base, Overlay, OverlayImm, Cursor, Window, WindowImm };
// Whether the channel is driven through a push buffer (DMA) or through registers in its user area (PIO, 6.3).
constexpr bool nv_evo_channel_is_pio(NvEvoFamily family, NvEvoChannelKind kind) {
  return kind == NvEvoChannelKind::Cursor || (family != NvEvoFamily::NvDisplay && kind == NvEvoChannelKind::OverlayImm);
}

struct NvEvoChannelId {
  NvEvoChannelKind kind = NvEvoChannelKind::Core;
  uint32_t index = 0;   // head (base, overlay, overlay-imm, cursor) or window (window, window-imm); 0 for the core
  uint32_t ctrl = 0;    // control index: CHAN_CTRL slot and interrupt bit
  uint32_t user = 0;    // user index: user area and RAMHT channel
};

// The control and user index of a channel (5.5). BadArgument for a kind the family does not have, or an index above its limit (EVO1: 2
// heads; EVO2: 4 heads; NVDisplay: 8 heads, 32 windows).
[[nodiscard]] NvEvoStatus nv_evo_channel(const NvEvoChip& chip, NvEvoChannelKind kind, uint32_t index, NvEvoChannelId& out);

// The user area of a channel (6.4): BAR0 offset and size.
struct NvEvoUserArea {
  uint32_t offset = 0;
  uint32_t size = 0;
};
NvEvoUserArea nv_evo_user_area(const NvEvoChip& chip, const NvEvoChannelId& channel);

// Push buffer limits (6.4): the words a 4 KiB push buffer can use (0x1000/4 - 1, minus 12 more when the tail bug applies).
constexpr uint32_t kNvEvoPushBytes = 0x1000;
constexpr uint32_t nv_evo_push_usable_words(const NvEvoChip& chip) { return kNvEvoPushBytes / 4 - 1 - (chip.push_tail_bug ? 12u : 0u); }
// RAMHT size in entries (6.5): 512 before GV100, 1024 from GV100.
constexpr uint32_t nv_evo_ramht_entries(const NvEvoChip& chip) { return chip.family == NvEvoFamily::NvDisplay ? 1024u : 512u; }
// EVO1 SOR count (1.3): 2, and 4 from G94. GT200 keeps the NV50/G84 SOR block (its SOR state is at the NV50 address, 5.4), so it has 2.
constexpr uint32_t nv_evo_evo1_sors(const NvEvoChip& chip) {
  return chip.display >= NvEvoDisplayImpl::G94 && chip.display != NvEvoDisplayImpl::Gt200 ? 4u : 2u;
}

const char* nv_evo_display_name(NvEvoDisplayImpl display);

}  // namespace hardware::nv_evo
