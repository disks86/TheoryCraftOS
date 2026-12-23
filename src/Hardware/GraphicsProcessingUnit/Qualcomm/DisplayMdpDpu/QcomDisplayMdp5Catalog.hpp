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

// The MDP5 per-SoC configuration (docs/Hardware/Qualcomm/DisplayMdpDpu.Mdp5Catalog.md): the shape of one entry. The entries are
// generated into QcomDisplayMdp5CatalogData.hpp; mdp5_config_for_minor() selects one by the MDP_HW_VERSION minor (7.3 step 1).
// Block bases are byte offsets in the MDP5 register region; a base of 0 in `intf` is an interface that is not there.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp4Mdp5Registers.hpp"

namespace hardware::qcom_display {

namespace mdp5_caps {
inline constexpr uint32_t kMdp5CapSmp = 1u << 0, kMdp5CapDsc = 1u << 1, kMdp5CapCdm = 1u << 2, kMdp5CapSrcSplit = 1u << 3;
inline constexpr uint32_t kMdp5PipeHflip = 1u << 0, kMdp5PipeVflip = 1u << 1, kMdp5PipeScale = 1u << 2, kMdp5PipeCsc = 1u << 3,
                          kMdp5PipeDecimation = 1u << 4, kMdp5PipeSwPixExt = 1u << 5, kMdp5PipeCursor = 1u << 6;
inline constexpr uint32_t kMdp5LmDisplay = 1u << 0, kMdp5LmWb = 1u << 1, kMdp5LmPair = 1u << 2;
}  // namespace mdp5_caps

// Pipe numbers are the `mdp5_pipe` enumeration (VIG0 = 1 .. CURSOR1 = 12).
inline constexpr uint32_t kMdp5PipeSlots = 13;
inline constexpr uint32_t kMdp5SmpClients = 32;

struct Mdp5SmpConfig {
  uint8_t mmb_count;
  uint32_t mmb_size;               // bytes
  uint64_t reserved_state;         // MMBs never handed out
  uint8_t clients[kMdp5PipeSlots]; // first client id per pipe (Y; Cr +1, Cb +2), 0: none
  uint8_t reserved[kMdp5SmpClients];   // MMBs pre-assigned per client id
};
template <uint32_t N>
struct Mdp5Blocks {
  uint8_t count;
  uint32_t base[N];
};
struct Mdp5CtlBlocks {
  uint8_t count;
  uint32_t base[6];
  uint32_t flush_hw_mask;
};
struct Mdp5PipeBlocks {
  uint8_t count;
  uint32_t base[4];
  uint32_t caps;
};
struct Mdp5LmInstance {
  int8_t id;                       // the mixer number (CTL LAYER register, flush bit); not always the index
  int8_t pp, dspp;                 // -1: none
  uint32_t caps;
};
struct Mdp5LmBlocks {
  uint8_t count;
  uint32_t base[6];
  Mdp5LmInstance instances[6];
  uint8_t nb_stages;
  uint32_t max_width, max_height;
};
struct Mdp5IntfBlocks {
  uint8_t count;
  uint32_t base[5];
  uint32_t connect[5];             // mdp5_intf_type
};
struct Mdp5Perf {
  uint32_t ab_inefficiency, ib_inefficiency, clk_inefficiency;   // percent; 0: not given
};

struct Mdp5Config {
  uint16_t minor;
  const char* name;
  uint32_t caps;
  uint32_t mdp_base;
  Mdp5SmpConfig smp;
  Mdp5CtlBlocks ctl;
  Mdp5PipeBlocks pipe_vig, pipe_rgb, pipe_dma, pipe_cursor;
  Mdp5LmBlocks lm;
  Mdp5Blocks<4> dspp;
  Mdp5Blocks<3> ad;
  Mdp5Blocks<4> pp;
  Mdp5Blocks<1> cdm;
  Mdp5Blocks<2> dsc;
  Mdp5IntfBlocks intf;
  Mdp5Perf perf;
  uint64_t max_clk;

  bool has_smp() const { return (caps & mdp5_caps::kMdp5CapSmp) != 0; }
  // The register base of a pipe (`mdp5_pipe` number), 0 when this SoC has no such pipe.
  uint32_t pipe_base(uint32_t pipe) const;
  // The pipe's capability bits, 0 when absent.
  uint32_t pipe_caps(uint32_t pipe) const;
};

// The configuration for an MDP_HW_VERSION minor (major must be 1), or null.
const Mdp5Config* mdp5_config_for_minor(uint32_t minor);
// All configurations, in the companion's order.
uint32_t mdp5_config_count();
const Mdp5Config* mdp5_config_at(uint32_t index);

}  // namespace hardware::qcom_display
