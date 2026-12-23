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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"

namespace hardware::nv_memfifo {

namespace {

using G = NvMemFifoGeneration;

G generation_of(uint16_t c) {
  if (c == 0x04 || c == 0x05) return G::Nv04;
  if (c == 0x10 || c == 0x11 || c == 0x15 || c == 0x1a) return G::Nv10;
  if (c == 0x17 || c == 0x18 || c == 0x1f || (c >= 0x20 && c <= 0x3f)) return G::Nv17;
  if ((c >= 0x40 && c <= 0x4e) || c == 0x63 || c == 0x67 || c == 0x68) return G::Nv40;
  if (c == 0x50) return G::Nv50;
  if (c >= 0x84 && c <= 0xaf) return G::G84;
  if (c >= 0xc0 && c <= 0xd9) return G::Fermi;
  if ((c >= 0xe0 && c <= 0xf1) || (c >= 0x106 && c <= 0x108)) return G::Kepler;
  if (c >= 0x117 && c <= 0x12b) return G::Maxwell;
  if (c >= 0x130 && c <= 0x13b) return G::Pascal;
  if (c == 0x140) return G::Volta;
  if (c >= 0x162 && c <= 0x168) return G::Turing;
  if ((c >= 0x170 && c <= 0x17f) || (c >= 0x190 && c <= 0x19f)) return G::Ampere;
  if (c >= 0x180 && c <= 0x18f) return G::Hopper;
  if (c >= 0x1a0 && c <= 0x1bf) return G::Blackwell;
  return G::Unknown;
}

// The channel class of table 1.1 (and the HostClasses headings).
uint32_t channel_class_of(G g, uint16_t c) {
  switch (g) {
    case G::Nv04: return 0x006b;
    case G::Nv10: return 0x006e;
    case G::Nv17: return 0x176e;
    case G::Nv40: return 0x406e;
    case G::Nv50: return 0x506f;
    case G::G84: return (c == 0xa3 || c == 0xa5 || c == 0xa8 || c == 0xaf) ? 0x866f : 0x826f;   // GT215, GT216, GT218, MCP89
    case G::Fermi: return 0x906f;
    case G::Kepler: return (c == 0xf0 || c == 0xf1) ? 0xa16f : 0xa06f;                           // GK110 / GK104, GK208, GK20A
    case G::Maxwell: return c >= 0x120 ? 0xb06f : 0xa16f;                                       // GM200 family / GM107
    case G::Pascal: return 0xc06f;
    case G::Volta: return 0xc36f;
    case G::Turing: return 0xc46f;
    case G::Ampere: return 0xc56f;
    case G::Hopper: return 0xc86f;
    case G::Blackwell: return c >= 0x1b0 ? 0xca6f : 0xc96f;
    case G::Unknown: break;
  }
  return 0;
}

}  // namespace

bool nvmf_describe_chip(uint16_t chipset, NvMemFifoChip* out) {
  NvMemFifoChip chip;
  const G g = generation_of(chipset);
  if (g == G::Unknown) [[unlikely]] {
    *out = chip;
    return false;
  }
  chip.chipset = chipset;
  chip.generation = g;
  chip.channel_class = channel_class_of(g, chipset);
  chip.gpfifo = g >= G::Nv50;

  // Channels (1.1) and the usable ids (7.2, 16).
  switch (g) {
    case G::Nv04: chip.channels = 16; break;
    case G::Nv10: case G::Nv17: case G::Nv40: chip.channels = 32; break;
    case G::Nv50: case G::G84: case G::Fermi: chip.channels = 128; break;
    case G::Kepler:
      chip.channels = chipset == 0xea ? 128 : (chipset >= 0x106 ? 1024 : 4096);
      break;
    case G::Maxwell: chip.channels = chipset >= 0x120 ? 0 : 2048; break;   // GM200+: 0x002008
    default: chip.channels = 0; break;                                     // from 0x002008, the runlist block or GSP-RM
  }
  if (g <= G::Nv40) {
    chip.first_channel = 0;
    chip.last_channel = chip.channels - 2;       // the last id is the "no channel" marker
  } else if (g <= G::G84) {
    chip.first_channel = 1;                      // channel 0 is the PIO channel of G80:GF100
    chip.last_channel = 126;                     // 127 is the marker
  } else {
    chip.first_channel = 0;
    chip.last_channel = chip.channels ? chip.channels - 1 : 0xFFFFFFFFu;   // read at run time: the caller checks against what it read
  }

  // Pre-NV50 RAMFC (10.5) and the instance block (9.4).
  if (g == G::Nv04 || g == G::Nv10) chip.ramfc_bytes = 32;
  if (g == G::Nv17) chip.ramfc_bytes = 64;
  if (g == G::Nv40) chip.ramfc_bytes = 128;
  if (g == G::Nv50 || g == G::G84) {
    chip.instance_block_bytes = 0x10000;
    chip.nv50_pd_offset = g == G::Nv50 ? 0x1400 : 0x200;
    chip.runlist_entry_bytes = 4;
  } else if (g >= G::Fermi) {
    chip.instance_block_bytes = 0x1000;
    chip.runlist_entry_bytes = g >= G::Volta ? 16 : 8;
  }

  // MMU (9.5) and VA width.
  if (g == G::Nv50 || g == G::G84) {
    chip.mmu = NvMemFifoMmuFormat::Nv50;
    chip.va_bits = 40;
  } else if (g == G::Fermi || g == G::Kepler || g == G::Maxwell) {
    chip.mmu = NvMemFifoMmuFormat::Gf100;
    chip.va_bits = 40;
  } else if (g >= G::Pascal && g <= G::Ampere) {
    chip.mmu = NvMemFifoMmuFormat::Ver2;
    chip.va_bits = 49;
  } else if (g >= G::Hopper) {
    chip.mmu = NvMemFifoMmuFormat::Ver3;
    chip.va_bits = 57;
  }
  chip.big_page_per_instance = chipset >= 0x120 && g >= G::Maxwell;
  chip.sparse = chip.big_page_per_instance;

  // PFIFO structure.
  if (g >= G::Fermi) chip.pbdma_stride = g >= G::Ampere ? 0x800 : 0x2000;
  chip.runlist_per_engine = g >= G::Kepler;
  chip.tsg = (g == G::Kepler && (chipset == 0xf0 || chipset == 0xf1)) || g >= G::Maxwell;
  chip.runqueue_selector = g >= G::Pascal;
  chip.replayable_faults = g >= G::Pascal;
  chip.subcontexts = g >= G::Volta;
  chip.fault_buffers = g >= G::Volta;
  chip.per_runlist_blocks = g >= G::Ampere;
  chip.gsp_optional = g >= G::Turing && g <= G::Ampere;
  chip.gsp_only = g >= G::Hopper;

  // USERMODE and the doorbell (5.11).
  if (g == G::Volta) {
    chip.usermode_base = 0x810000;
    chip.doorbell = NvMemFifoDoorbell::Volta;
  } else if (g == G::Turing) {
    chip.usermode_base = 0xbb0000;
    chip.doorbell = NvMemFifoDoorbell::Turing;
  } else if (g == G::Ampere) {
    chip.usermode_base = 0xbb0000;
    chip.doorbell = NvMemFifoDoorbell::Ampere;
  } else if (g == G::Hopper || (g == G::Blackwell && chipset < 0x1b0)) {
    chip.doorbell = NvMemFifoDoorbell::Ampere;           // the USERMODE object comes from GSP-RM (usermode_base 0)
  } else if (g == G::Blackwell) {
    chip.doorbell = NvMemFifoDoorbell::Blackwell;
  }

  // Integrated parts (1.2, 9.1, 9.5.2).
  chip.nv44_class = chipset == 0x44 || chipset == 0x46 || chipset == 0x4a || chipset == 0x4c || chipset == 0x4e || chipset == 0x63 ||
                    chipset == 0x67 || chipset == 0x68;
  if (chipset == 0x1a || chipset == 0x1f) {
    chip.integrated = chip.stolen_memory = chip.host_bridge_vram = true;
  }
  if (chipset == 0x4c || chipset == 0x4e || chipset == 0x63 || chipset == 0x67 || chipset == 0x68) {
    chip.integrated = chip.stolen_memory = true;
  }
  if (chipset == 0xaa || chipset == 0xac || chipset == 0xaf) {
    chip.integrated = chip.stolen_memory = true;
  }
  if (chipset == 0xea || chipset == 0x12b || chipset == 0x13b) {
    chip.integrated = chip.tegra = true;
    chip.system_noncoherent_aperture = chipset == 0xea ? 3 : 0;
  }
  *out = chip;
  return true;
}

const char* nvmf_generation_name(NvMemFifoGeneration generation) {
  switch (generation) {
    case G::Nv04: return "NV04";
    case G::Nv10: return "NV10";
    case G::Nv17: return "NV17";
    case G::Nv40: return "NV40";
    case G::Nv50: return "NV50";
    case G::G84: return "G84";
    case G::Fermi: return "Fermi";
    case G::Kepler: return "Kepler";
    case G::Maxwell: return "Maxwell";
    case G::Pascal: return "Pascal";
    case G::Volta: return "Volta";
    case G::Turing: return "Turing";
    case G::Ampere: return "Ampere";
    case G::Hopper: return "Hopper";
    case G::Blackwell: return "Blackwell";
    case G::Unknown: break;
  }
  return "unknown";
}

Optional<uint8_t> nvmf_instance_bar_resource(const NvMemFifoChip& chip, bool bar0_64bit, bool bar1_64bit) {
  if (!chip.has_bar2()) return {};
  const uint8_t index = static_cast<uint8_t>((bar0_64bit ? 2 : 1) + (bar1_64bit ? 2 : 1));
  return index;
}

Optional<uint32_t> nvmf_doorbell_token(const NvMemFifoChip& chip, uint32_t runlist, uint32_t channel) {
  switch (chip.doorbell) {
    case NvMemFifoDoorbell::Turing:
      // [11:0] channel, [22:16] runlist (the CLEAR_FAULTED handle has the same fields, 10.8).
      if (channel > 0xfff || runlist > 0x7f) [[unlikely]] return {};
      return (runlist << 16) | channel;
    case NvMemFifoDoorbell::Ampere:
      // The doorbell id is the 16-bit field +0x008 [31:16] of the runlist block.
      if (channel > 0xffff || runlist > 0xffff) [[unlikely]] return {};
      return (runlist << 16) | channel;
    case NvMemFifoDoorbell::Blackwell:
      if (channel > 0xffff || runlist > 0x3fff) [[unlikely]] return {};   // must not reach bit 30
      return (uint32_t{1} << 30) | (runlist << 16) | channel;
    case NvMemFifoDoorbell::Volta:   // no token form in the document
    case NvMemFifoDoorbell::None:
      break;
  }
  return {};
}

}  // namespace hardware::nv_memfifo
