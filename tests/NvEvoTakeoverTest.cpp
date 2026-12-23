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

// The VBIOS takeover of the NvEvo unit (DisplayEvo.md 7.5 step 7, 12.3.6) against a register model holding the armed state the VBIOS
// left: the mode read back from the raster words (and the round trip through 12.2.1), the refresh rate, the DP link read back from
// SOR_CLK and DP_CTRL on G94, GF119 and GA102, the boot state of a G94 dual-link TMDS head, a GF119 DP head with a clock that is not a
// whole kHz and a GV100 head, and the restating methods: the OR's SET_CONTROL equal to the armed word, the raster words equal to the
// armed ones and the clock to the hertz, the NVDisplay depth code unchanged. Failure paths: GSP-RM, NV04, undecodable and all-ones state.
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "FakeNvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHeadMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoTakeover.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

NvEvoDcbOutput dcb(uint8_t type, uint8_t or_mask, uint8_t link) {
  NvEvoDcbOutput o;
  o.type = type;
  o.or_mask = or_mask;
  o.link = link;
  o.heads = 3;
  o.i2c_index = 0;
  return o;
}

NvEvoResources resources(uint32_t heads, uint32_t dacs, uint32_t sors, uint32_t piors) {
  NvEvoResources r;
  r.head_mask = heads, r.dac_mask = dacs, r.sor_mask = sors, r.pior_mask = piors;
  return r;
}

struct Rig {
  RegisterModel bar{"bar0", 0x1000000};
  FakeDriverTime time;
  nvevotest::FakeNvEvoBios bios;
  NvEvoChip c;
  NvEvoOutputs outputs;
  NvEvoSuperStage stage;
  Rig(uint32_t chipset, const NvEvoResources& r) : c(chip(chipset)), outputs(bar, time, c), stage(bar, c, r, outputs, bios) {}
};

// 1920x1080 at 148.5 MHz (CEA 16) in the engine's words: blank end, blank start, total, sync end (v << 16 | h).
constexpr uint32_t kBlankEnd = 40u << 16 | 191u, kBlankStart = 1120u << 16 | 2111u, kTotal = 1125u << 16 | 2200u, kSyncEnd = 4u << 16 | 43u;

NvEvoHeadState state_1080p(uint32_t hz) {
  NvEvoHeadState s;
  s.pixel_clock_hz = hz;
  s.h_total = 2200, s.v_total = 1125, s.h_sync_end = 43, s.v_sync_end = 4, s.h_blank_end = 191, s.v_blank_end = 40;
  s.h_blank_start = 2111, s.v_blank_start = 1120;
  return s;
}

void mode_from_state() {
  NvEvoMode m;
  CHECK(nv_evo_mode_from_head_state(state_1080p(148500000), m) == NvEvoStatus::Ok);
  CHECK(m.hdisplay == 1920 && m.hsync_start == 2008 && m.hsync_end == 2052 && m.htotal == 2200);
  CHECK(m.vdisplay == 1080 && m.vsync_start == 1084 && m.vsync_end == 1089 && m.vtotal == 1125 && m.clock_khz == 148500 && !m.interlaced);
  // The round trip through 12.2.1 gives the same words.
  NvEvoRaster r;
  CHECK(nv_evo_raster(m, r) == NvEvoStatus::Ok);
  CHECK(r.h_active == 2200 && r.h_synce == 43 && r.h_blanke == 191 && r.h_blanks == 2111);
  CHECK(r.v_active == 1125 && r.v_synce == 4 && r.v_blanke == 40 && r.v_blanks == 1120);
  CHECK(nv_evo_head_refresh_millihz(state_1080p(148500000)) == 60000);
  CHECK(nv_evo_head_refresh_millihz(state_1080p(148351648)) == 59940);
  NvEvoHeadState s = state_1080p(148500000);
  s.h_total = 0;
  CHECK(nv_evo_head_refresh_millihz(s) == 0);
  // Words no mode produces.
  CHECK(nv_evo_mode_from_head_state(state_1080p(0), m) == NvEvoStatus::BadArgument && m.hdisplay == 0);
  CHECK(nv_evo_mode_from_head_state(state_1080p(999), m) == NvEvoStatus::BadArgument);
  s = state_1080p(148500000);
  s.h_blank_start = s.h_blank_end;   // no active area
  CHECK(nv_evo_mode_from_head_state(s, m) == NvEvoStatus::BadArgument);
  s = state_1080p(148500000);
  s.v_blank_start = s.v_total;       // active reaches the total
  CHECK(nv_evo_mode_from_head_state(s, m) == NvEvoStatus::BadArgument);
  s = state_1080p(148500000);
  s.h_sync_end = 192;                // the sync ends after the blanking
  CHECK(nv_evo_mode_from_head_state(s, m) == NvEvoStatus::BadArgument);
  s = state_1080p(148500000);
  s.h_blank_end = 0;                 // sync start would be at the total: the active area overlaps the sync
  CHECK(nv_evo_mode_from_head_state(s, m) == NvEvoStatus::BadArgument);
  s = NvEvoHeadState{};
  CHECK(nv_evo_mode_from_head_state(s, m) == NvEvoStatus::BadArgument);
}

void dp_link_readback() {
  {
    RegisterModel bar{"bar0", 0x1000000};
    NvEvoDpLinkConfig l;
    // G94: SOR 2, sublink B (+0x80): DP_CTRL lanes 0x3, enhanced framing; SOR_CLK bit 18 = 2.7 Gb/s.
    bar.poke(0x61c000 + 2 * 0x800 + 0x80 + 0x10c, 0x3u << 16 | 0x4000u);
    bar.poke(0x614300 + 2 * 0x800, 0x00040000u);
    CHECK(nv_evo_read_dp_link(bar, chip(0x94), 2, 2, l) == NvEvoStatus::Ok && l.lanes == 2 && l.bw == 0x0a && l.enhanced_framing);
    bar.poke(0x614300 + 2 * 0x800, 0);
    CHECK(nv_evo_read_dp_link(bar, chip(0x94), 2, 2, l) == NvEvoStatus::Ok && l.bw == 0x06);
    // Sublink A of the same SOR has no lanes: no link.
    CHECK(nv_evo_read_dp_link(bar, chip(0x94), 2, 1, l) == NvEvoStatus::Ok && l.lanes == 0 && l.bw == 0);
    CHECK(nv_evo_read_dp_link(bar, chip(0x94), 4, 1, l) == NvEvoStatus::BadArgument);
    CHECK(nv_evo_read_dp_link(bar, chip(0x94), 0, 0, l) == NvEvoStatus::BadArgument);
    CHECK(nv_evo_read_dp_link(bar, chip(0x50), 0, 1, l) == NvEvoStatus::Unsupported);
    bar.poke(0x61c000 + 0x10c, 0xffffffffu);
    CHECK(nv_evo_read_dp_link(bar, chip(0x94), 0, 1, l) == NvEvoStatus::DeviceLost);
  }
  {
    RegisterModel bar{"bar0", 0x1000000};
    NvEvoDpLinkConfig l;
    // GF119: bits 22:18 are the DPCD code (5.4 Gb/s), four lanes.
    bar.poke(0x61c000 + 0x10c, 0xfu << 16);
    bar.poke(0x612300, 0x14u << 18 | 0x101u);
    CHECK(nv_evo_read_dp_link(bar, chip(0xd9), 0, 1, l) == NvEvoStatus::Ok && l.lanes == 4 && l.bw == 0x14 && !l.enhanced_framing);
    bar.poke(0x612300, 0x07u << 18);   // not a DPCD rate
    CHECK(nv_evo_read_dp_link(bar, chip(0xd9), 0, 1, l) == NvEvoStatus::BadArgument);
    // GA102: the LINK_SPEED codes.
    const uint8_t expect[8] = {0x06, 0x0a, 0x14, 0x1e, 0x08, 0x09, 0x0c, 0x10};
    for (uint32_t code = 0; code < 8; ++code) {
      bar.poke(0x612300, code << 18);
      CHECK(nv_evo_read_dp_link(bar, chip(0x172), 0, 1, l) == NvEvoStatus::Ok && l.bw == expect[code] && l.lanes == 4);
    }
    bar.poke(0x612300, 9u << 18);
    CHECK(nv_evo_read_dp_link(bar, chip(0x172), 0, 1, l) == NvEvoStatus::BadArgument);
  }
}

void g94_tmds() {
  Rig rig(0x94, resources(0x3, 0x7, 0xf, 0x7));
  rig.bios.dcb_ = {dcb(dcb_type::kCrt, 1, 0), dcb(dcb_type::kTmds, 2, 3)};
  // SOR 1 armed on head 0: dual TMDS, both syncs negative, 24 bpp (G94 SOR state at 0x610794 + i*8, armed +4).
  const uint32_t armed = 0x00050000u | 0x3000u | 0x0500u | 0x1u;
  rig.bar.poke(0x6107a0, armed);
  const uint32_t b = 0x610ae8 + 4;   // head 0 armed
  rig.bar.poke(b + 0x00, kBlankEnd);
  rig.bar.poke(b + 0x08, kBlankStart);
  rig.bar.poke(b + 0x10, kTotal);
  rig.bar.poke(b + 0x18, kSyncEnd);
  rig.bar.poke(0x610ad0 + 4, 148500);
  NvEvoBootState boot;
  CHECK(nv_evo_read_boot_state(rig.bar, rig.c, rig.stage, 0x3, false, boot) == NvEvoStatus::Ok);
  CHECK(boot.count == 1 && boot.lit_heads == 1 && boot.undecodable == 0 && boot.find(1) == nullptr);
  const NvEvoBootHead* h = boot.find(0);
  CHECK(h != nullptr);
  if (!h) return;
  CHECK(h->output.found && h->output.type == NvEvoOrType::Sor && h->output.index == 1 && h->output.state.protocol == 5);
  CHECK(h->output.state.link_mask == 3 && h->output.state.depth == 5 && h->output.state.hsync_negative && h->output.state.vsync_negative);
  CHECK(h->output.has_output && h->output.dcb_index == 1);
  CHECK(h->mode.hdisplay == 1920 && h->mode.vdisplay == 1080 && h->refresh_millihz == 60000 && h->dp_link.lanes == 0);

  NvEvoMethodList list;
  CHECK(nv_evo_takeover_methods(rig.c, *h, list) == NvEvoStatus::Ok);
  uint32_t v = 0;
  // The SET_CONTROL equals the armed word (owner, protocol, polarities, depth).
  CHECK(list.find(nv_evo_or_control_offset(rig.c, NvEvoOrType::Sor, 1), v) && v == armed);
  // The head's raster: every word nv_evo_head_mode writes for the same mode is the same.
  NvEvoRaster r;
  CHECK(nv_evo_raster(h->mode, r) == NvEvoStatus::Ok);
  NvEvoMethodList ref;
  CHECK(nv_evo_head_mode(rig.c, 0, r, ref) == NvEvoStatus::Ok && ref.size() > 4);
  for (uint32_t i = 0; i < ref.size(); ++i) {
    uint32_t got = 0;
    CHECK(list.find(ref.offsets()[i], got) && got == ref.data()[i]);
  }
}

void gf119_dp_exact_clock() {
  Rig rig(0xd9, resources(0x3, 0x7, 0xf, 0));
  rig.bios.dcb_ = {dcb(dcb_type::kDp, 1, 1)};
  // SOR 0 armed on head 1, DP link A (GF119 SOR state at 0x640200 + i*0x20, assembly +0x20000).
  rig.bar.poke(0x640200, 0x0802u);
  const uint32_t b = 0x640000 + 0x300;
  rig.bar.poke(b + 0x404, 5u << 6 | 1u << 4 | 2u);   // 24 bpp, vsync negative, CRC mode 2
  rig.bar.poke(b + 0x414, kTotal);
  rig.bar.poke(b + 0x418, kSyncEnd);
  rig.bar.poke(b + 0x41c, kBlankEnd);
  rig.bar.poke(b + 0x420, kBlankStart);
  rig.bar.poke(b + 0x450, 148351648);   // 59.94 Hz: not a whole kHz
  rig.bar.poke(0x61c000 + 0x10c, 0xfu << 16 | 0x4000u);
  rig.bar.poke(0x612300, 0x0au << 18);
  NvEvoBootState boot;
  CHECK(nv_evo_read_boot_state(rig.bar, rig.c, rig.stage, 0xf, false, boot) == NvEvoStatus::Ok);
  CHECK(boot.count == 1 && boot.lit_heads == 2);
  const NvEvoBootHead* h = boot.find(1);
  CHECK(h != nullptr);
  if (!h) return;
  CHECK(h->state.depth == 5 && h->state.vsync_negative && !h->state.hsync_negative && h->state.crc_mode == 2);
  CHECK(h->dp_link.lanes == 4 && h->dp_link.bw == 0x0a && h->dp_link.enhanced_framing && h->refresh_millihz == 59940);
  CHECK(h->mode.clock_khz == 148352);
  NvEvoMethodList list;
  CHECK(nv_evo_takeover_methods(rig.c, *h, list) == NvEvoStatus::Ok);
  uint32_t v = 0;
  CHECK(list.find(nv_evo_or_control_offset(rig.c, NvEvoOrType::Sor, 0), v) && (v & 0xfu) == 2 && (v >> 8 & 0xfu) == 8);
  // HEAD_SET_PIXEL_CLOCK_FREQUENCY (907d 0x404 + 0x300 * h - 0x404 + 0x450 = 0x450 + h * 0x300) carries the exact Hz, as does _MAX.
  CHECK(list.find(0x450 + 0x300, v) && v == 148351648u);
  // HEAD_SET_CONTROL_OUTPUT_RESOURCE: CRC mode 2, vsync negative (bit 4), depth 5 (bits 9:6).
  CHECK(list.find(0x404 + 0x300, v) && v == (5u << 6 | 1u << 4 | 2u));
}

void gv100_depth() {
  Rig rig(0x140, resources(0xf, 0, 0xf, 0));
  rig.bios.dcb_ = {dcb(dcb_type::kTmds, 4, 1)};
  // SOR 2 armed (0x680300 + i*0x20 + 0x8000) on head 0, TMDS A; head 0 armed at 0x682000 + 0x8000.
  rig.bar.poke(0x680300 + 2 * 0x20 + 0x8000, 0x0101u);
  const uint32_t b = 0x682000 + 0x8000;
  rig.bar.poke(b + 0x004, 4u << 4 | 1u << 2);   // 24 bpp in the NVDisplay code, hsync negative
  rig.bar.poke(b + 0x00c, 148500000);
  rig.bar.poke(b + 0x064, kTotal);
  rig.bar.poke(b + 0x068, kSyncEnd);
  rig.bar.poke(b + 0x06c, kBlankEnd);
  rig.bar.poke(b + 0x070, kBlankStart);
  NvEvoBootState boot;
  CHECK(nv_evo_read_boot_state(rig.bar, rig.c, rig.stage, 0xf, false, boot) == NvEvoStatus::Ok && boot.count == 1);
  const NvEvoBootHead* h = boot.find(0);
  CHECK(h != nullptr && h->output.index == 2);
  if (!h) return;
  NvEvoMethodList list;
  CHECK(nv_evo_takeover_methods(rig.c, *h, list) == NvEvoStatus::Ok);
  uint32_t v = 0;
  CHECK(list.find(0x2004, v) && (v >> 4 & 0xfu) == 4 && (v >> 2 & 1u) == 1 && (v >> 3 & 1u) == 0);
  // An NVDisplay depth code the builder cannot carry.
  NvEvoBootHead bad = *h;
  bad.state.depth = 9;
  list.clear();
  CHECK(nv_evo_takeover_methods(rig.c, bad, list) == NvEvoStatus::BadArgument);
  bad = *h;
  bad.output.found = false;
  CHECK(nv_evo_takeover_methods(rig.c, bad, list) == NvEvoStatus::BadArgument);
}

void failures() {
  {
    // GSP-RM: the state is RM's; AD102 always runs it.
    Rig rig(0x162, resources(0xf, 0, 0xf, 0));
    NvEvoBootState boot;
    CHECK(nv_evo_read_boot_state(rig.bar, rig.c, rig.stage, 0xf, true, boot) == NvEvoStatus::GspOwned);
    Rig ad(0x192, resources(0xf, 0, 0xf, 0));
    CHECK(nv_evo_read_boot_state(ad.bar, ad.c, ad.stage, 0xf, false, boot) == NvEvoStatus::GspOwned);
    // Without GSP-RM a TU102 with nothing armed has nothing lit.
    CHECK(nv_evo_read_boot_state(rig.bar, rig.c, rig.stage, 0xf, false, boot) == NvEvoStatus::Ok && boot.count == 0 && boot.lit_heads == 0);
  }
  {
    Rig rig(0x04, resources(0x1, 0, 0, 0));
    NvEvoBootState boot;
    CHECK(nv_evo_read_boot_state(rig.bar, rig.c, rig.stage, 0x1, false, boot) == NvEvoStatus::Unsupported);
  }
  {
    // An armed OR whose head reads zeros: not taken over, counted.
    Rig rig(0xd9, resources(0x3, 0, 0x1, 0));
    rig.bar.poke(0x640200, 0x0101u);
    NvEvoBootState boot;
    CHECK(nv_evo_read_boot_state(rig.bar, rig.c, rig.stage, 0x3, false, boot) == NvEvoStatus::Ok && boot.count == 0 && boot.undecodable == 1);
    // All-ones: the device is gone.
    rig.bar.poke(0x640200, 0xffffffffu);
    CHECK(nv_evo_read_boot_state(rig.bar, rig.c, rig.stage, 0x3, false, boot) == NvEvoStatus::DeviceLost);
  }
}

}  // namespace

int main() {
  mode_from_state();
  dp_link_readback();
  g94_tmds();
  gf119_dp_exact_clock();
  gv100_depth();
  failures();
  if (g_failed) {
    printf("NvEvoTakeoverTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoTakeoverTest: all passed\n");
  return 0;
}
