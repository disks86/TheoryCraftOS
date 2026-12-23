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

// The display engine of the NvEvo unit against the display model of tests/FakeNvEvoDisplay.hpp (DisplayEvo.md 6.3, 6.4, 7.2 to 7.4): init
// and fini of EVO1, EVO2 (with the GP102 registers) and NVDisplay (GV100 and TU102 layouts), the VBIOS hand-over, every channel kind's start
// and stop with its exact register sequence, PIO method writes, awaken enables, and the timeout and device-lost paths; and a core channel
// driven end to end with a push buffer and the instance block.
#include <stdio.h>
#include <vector>
#include "FakeNvEvoDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsEvo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsNvd.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPush.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeNvEvoDisplay;
using W = drivertest::RegisterModel::Write;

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

NvEvoChannelId channel(const NvEvoChip& c, NvEvoChannelKind kind, uint32_t index) {
  NvEvoChannelId id;
  if (nv_evo_channel(c, kind, index, id) != NvEvoStatus::Ok) ++g_failed;
  return id;
}

bool clean(const FakeNvEvoDisplay& fake) {
  for (const auto& v : fake.bar.violations()) printf("  violation: %s\n", v.c_str());
  return fake.bar.violations().empty();
}

void evo1_init() {
  const NvEvoChip c = chip(0x94);
  FakeNvEvoDisplay fake(c);
  fake.bar.poke(0x614004, (0x7u << 20) | (0xfu << 24) | (0x1u << 28));
  fake.bar.poke(0x616100 + 0x800 + 8, 0x1234);
  fake.bar.poke(0x61a000 + 2 * 0x800, 0xd2);
  fake.bar.poke(0x61c000 + 3 * 0x800, 0x53);
  fake.bar.poke(0x61e000 + 0x800, 0x71);
  fake.set_vbios_owned();
  NvEvoEngine engine(c, fake.bar, fake.time);
  CHECK(engine.init({0x1230000, NvEvoMemory::Vram, false}) == NvEvoStatus::Ok);
  CHECK(engine.initialized());
  CHECK(fake.bar.peek(0x610184) == fake.bar.peek(0x614004));
  CHECK(fake.bar.peek(0x610190 + 0x10 + 8) == 0x1234);
  CHECK(fake.bar.peek(0x6101d0 + 8) == 0xd2 && fake.bar.peek(0x6101e0 + 12) == 0x53 && fake.bar.peek(0x6101f0 + 4) == 0x71);
  CHECK(fake.bar.wrote_in_order({{0x610184, fake.bar.peek(0x614004)}, {0x610024, 0x100}, {0x6194e8, 0x2}, {0x610010, 0x12309},
                                 {0x61002c, 0x370}, {0x610028, 0}}));
  CHECK((fake.bar.peek(0x6194e8) & 3) == 0);
  CHECK(engine.resources().dac_mask == 7 && engine.resources().sor_mask == 0xf && engine.resources().pior_mask == 1);
  engine.fini();
  CHECK(!engine.initialized());
  CHECK(fake.bar.wrote_in_order({{0x610024, 0}, {0x610020, 0}}));
  // Before G94 only two SORs are copied.
  const NvEvoChip nv50 = chip(0x50);
  FakeNvEvoDisplay old(nv50);
  NvEvoEngine e50(nv50, old.bar, old.time);
  CHECK(e50.init({0x10000, NvEvoMemory::Vram, false}) == NvEvoStatus::Ok);
  CHECK(old.bar.writes_to(0x6101e0 + 8).empty() && old.bar.writes_to(0x6101e0 + 4).size() == 1);
  CHECK(old.bar.writes_to(0x610024).empty());   // the VBIOS did not ask: no hand-over writes
  CHECK(clean(fake) && clean(old));
}

void init_failures() {
  {
    const NvEvoChip c = chip(0xa3);
    FakeNvEvoDisplay fake(c);
    fake.set_vbios_owned();
    fake.vbios_stuck = true;
    NvEvoEngine engine(c, fake.bar, fake.time);
    const uint64_t t0 = fake.time.now_us();
    CHECK(engine.init({0x10000, NvEvoMemory::Vram, false}) == NvEvoStatus::Timeout);
    CHECK(fake.time.now_us() - t0 >= NvEvoEngine::kTimeoutUs && !engine.initialized());
    CHECK(fake.bar.writes_to(0x610010).empty());   // nothing after the failed hand-over
    CHECK(engine.init({0x18000, NvEvoMemory::Vram, false}) == NvEvoStatus::BadArgument);
    CHECK(engine.init({0x10000, NvEvoMemory::SysCoherent, false}) == NvEvoStatus::BadArgument);
    CHECK(engine.init({1ull << 40, NvEvoMemory::Vram, false}) == NvEvoStatus::BadArgument);
    fake.bar.set_dead(true);
    CHECK(engine.init({0x10000, NvEvoMemory::Vram, false}) == NvEvoStatus::DeviceLost);
  }
  {
    const NvEvoChip c = chip(0x40);
    FakeNvEvoDisplay fake(c);
    NvEvoEngine engine(c, fake.bar, fake.time);
    CHECK(engine.init({0x10000, NvEvoMemory::Vram, false}) == NvEvoStatus::Unsupported);
  }
  {
    const NvEvoChip c = chip(0x194);   // AD102: GSP-RM only
    FakeNvEvoDisplay fake(c);
    NvEvoEngine engine(c, fake.bar, fake.time);
    CHECK(engine.init({0x10000, NvEvoMemory::Vram, false}) == NvEvoStatus::Unsupported);
    CHECK(engine.init({0x10000, NvEvoMemory::Vram, true}) == NvEvoStatus::GspOwned);
    CHECK(fake.bar.write_count() == 0);
  }
  {
    const NvEvoChip c = chip(0x140);
    FakeNvEvoDisplay fake(c);
    NvEvoEngine engine(c, fake.bar, fake.time);
    CHECK(engine.init({0x10000, NvEvoMemory::Vm, false}) == NvEvoStatus::BadArgument);
    CHECK(engine.init({1ull << 47, NvEvoMemory::Vram, false}) == NvEvoStatus::BadArgument);
    fake.set_vbios_owned();
    fake.vbios_stuck = true;
    CHECK(engine.init({0x10000, NvEvoMemory::Vram, false}) == NvEvoStatus::Timeout);
  }
}

void evo2_init() {
  const NvEvoChip c = chip(0x132);
  FakeNvEvoDisplay fake(c);
  fake.bar.poke(0x612004, 0x00000f05u);   // heads 0 and 2, no DACs, SORs 0-3
  fake.bar.poke(0x022448, 4);
  fake.bar.poke(0x616104 + 2 * 0x800, 0xa1);
  fake.bar.poke(0x61c000 + 3 * 0x800, 0x5003);
  fake.bar.poke(0x616308, 0x111);
  fake.bar.poke(0x616308 + 2 * 0x800, 0x101);
  fake.set_vbios_owned();
  NvEvoEngine engine(c, fake.bar, fake.time);
  CHECK(engine.init({0x20000, NvEvoMemory::Vram, false}) == NvEvoStatus::Ok);
  CHECK(fake.bar.peek(0x6101b4 + 2 * 0x800) == 0xa1 && fake.bar.writes_to(0x6101b4 + 0x800).empty());
  CHECK(fake.bar.peek(0x6301c4 + 3 * 0x800) == 0x5003 && fake.bar.writes_to(0x6301c4 + 4 * 0x800).empty());
  CHECK(fake.bar.writes_to(0x6101c0).empty());
  CHECK(fake.bar.wrote_in_order({{0x6100ac, 0x100}, {0x6194e8, 0x2}, {0x610010, 0x209}, {0x610090, 0}, {0x6100a0, 0}, {0x6100b0, 0x307}}));
  CHECK(fake.bar.peek(0x616308) == 0x010 && fake.bar.peek(0x616308 + 2 * 0x800) == 0x010);
  CHECK(fake.bar.writes_to(0x616308 + 0x800).empty());
  engine.fini();
  CHECK(fake.bar.peek(0x6100b0) == 0);
  CHECK(clean(fake));
}

void nvd_init(uint32_t chipset) {
  const NvEvoChip c = chip(chipset);
  const bool tu = chipset >= 0x162;
  FakeNvEvoDisplay fake(c);
  fake.bar.poke(0x610060, 0x00000503u);   // heads 0, 1; SORs 0, 2
  fake.bar.poke(0x610064, 0x0000000fu);   // windows 0-3
  fake.bar.poke(0x610074, (4u << 20) | (2u << 8) | 2u);
  fake.bar.poke(0x610068, 0x00000777u);
  fake.bar.poke(0x61c000 + 2 * 0x800, 0x0300ff0fu);
  fake.bar.poke(0x616300 + 0x800, 0x10a00u);
  for (uint32_t w = 0; w < 6; ++w) {
    fake.bar.poke((tu ? 0x616140u : 0x616100u) + 0x800 + w * 4, 0x100 + w);
    fake.bar.poke((tu ? 0x630100u : 0x630050u) + 3 * 0x800 + w * 4, 0x200 + w);
  }
  for (uint32_t i = 0; i < 4; ++i) fake.bar.poke(0x62e000 + i * 4, 0x300 + i);
  fake.set_vbios_owned();
  NvEvoEngine engine(c, fake.bar, fake.time);
  CHECK(engine.init({0x7f0010000ull, NvEvoMemory::SysCoherent, false}) == NvEvoStatus::Ok);
  CHECK((fake.bar.peek(0x6254e8) & 3) == 0);
  CHECK(fake.bar.peek(0x640008) == (tu ? 0x21u : 0x777u));
  CHECK(fake.bar.peek(0x640000) == 0x00000503u);
  CHECK(fake.bar.peek(0x640144 + 2 * 8) == 0x0300ff0fu && fake.bar.writes_to(0x640144 + 8).empty());
  CHECK(fake.bar.peek(0x640048 + 0x20) == 0x10a00u);
  const uint32_t postcomp_words = tu ? 5 : 6;
  for (uint32_t w = 0; w < 6; ++w) {
    const uint32_t at = (tu ? 0x640680u : 0x640030u) + 0x20 + w * 4;
    CHECK(w < postcomp_words ? fake.bar.peek(at) == 0x100 + w : fake.bar.writes_to(at).empty());
    CHECK(fake.bar.peek((tu ? 0x640780u : 0x6401e4u) + 3 * 0x20 + w * 4) == 0x200 + w);
  }
  CHECK(fake.bar.peek(0x640004) == 0xf);
  CHECK(((fake.bar.peek(0x64000c) >> 8) & 1) == (tu ? 1u : 0u));
  for (uint32_t i = 0; i < 4; ++i) CHECK(i < (tu ? 3u : 4u) ? fake.bar.peek(0x640010 + i * 4) == 0x300 + i : fake.bar.writes_to(0x640010 + i * 4).empty());
  CHECK(fake.bar.wrote_in_order({{0x640010, 0x300}, {0x610078, 1}, {0x610010, 0xb}, {0x610014, 0x7f001}}));
  CHECK(fake.bar.peek(0x611cf0) == 0x187 && fake.bar.peek(0x611db0) == 0x187 && fake.bar.peek(0x611cec) == 0x30001 && fake.bar.peek(0x611dac) == 0);
  CHECK(fake.bar.peek(0x611ce8) == 0xf && fake.bar.peek(0x611ce4) == 0xf && fake.bar.peek(0x611cc0 + 4) == 4 && fake.bar.writes_to(0x611cc0 + 8).empty());
  CHECK(fake.bar.writes_to(0x611cf4).size() == 1 && fake.bar.writes_to(0x611db4).size() == 1);
  CHECK(engine.resources().windows == 4 && engine.resources().head_mask == 3);
  engine.fini();
  CHECK(fake.bar.peek(0x611db0) == 0);
  CHECK(clean(fake));
}

void evo_channels(uint32_t chipset) {
  const NvEvoChip c = chip(chipset);
  const bool evo1 = c.family == NvEvoFamily::Evo1;
  const bool gp102 = c.gp102_push_registers;
  FakeNvEvoDisplay fake(c);
  if (!evo1) fake.bar.poke(0x612004, 0x00000f0fu);
  NvEvoEngine engine(c, fake.bar, fake.time);
  const NvEvoChannelId core = channel(c, NvEvoChannelKind::Core, 0);
  CHECK(engine.start_dma(core, 0x1000, NvEvoMemory::SysCoherent, 0) == NvEvoStatus::BadArgument);   // before init
  CHECK(engine.init({0x10000, NvEvoMemory::Vram, false}) == NvEvoStatus::Ok);

  // Core: the VBIOS left it in state 2; the start unsticks it first.
  const uint32_t ctrl0 = evo1 ? 0x610200u : 0x610490u;
  const uint32_t push0 = evo1 ? 0x610204u : gp102 ? 0x611494u : 0x610494u;
  fake.bar.poke(ctrl0, 0x00020000u);
  fake.bar.clear_log();
  CHECK(engine.start_dma(core, 0x12345000ull, NvEvoMemory::SysCoherent, 0) == NvEvoStatus::Ok);
  CHECK(fake.bar.wrote_in_order({{ctrl0, 0x00820000u}, {push0, 0x00123453u}, {push0 + 4, 0x00010000u}, {push0 + 8, evo1 ? 0u : 1u},
                                 {ctrl0, 0x00800010u}, {0x640000, 0}, {ctrl0, 0x01000013u}}));
  CHECK((fake.bar.peek(ctrl0) & 0x80000000u) == 0);
  if (evo1) CHECK((fake.bar.peek(0x610028) & 0x00010001u) == 0x00010000u);
  else CHECK(fake.bar.peek(0x6100a0) & 1u);

  // Base channel of head 1 with a saved PUT.
  const NvEvoChannelId base = channel(c, NvEvoChannelKind::Base, 1);
  const uint32_t ctrl2 = ctrl0 + base.ctrl * 0x10;
  fake.bar.clear_log();
  CHECK(engine.start_dma(base, 0x80000, NvEvoMemory::Vram, 0x120) == NvEvoStatus::Ok);
  CHECK(fake.bar.wrote_in_order({{push0 + base.ctrl * 0x10, 0x801u}, {push0 + base.ctrl * 0x10 + 8, evo1 ? base.ctrl : 1u},
                                 {0x640000 + base.user * 0x1000, 0x120}, {ctrl2, 0x13}}));
  CHECK(fake.bar.writes_to(ctrl0).empty());   // no unstick for other channels
  fake.bar.poke(0x640000 + base.user * 0x1000, 0x2a4);
  uint32_t saved = 0;
  fake.bar.clear_log();
  CHECK(engine.stop_dma(base, saved) == NvEvoStatus::Ok && saved == 0x2a4);
  const auto ctrl_writes = fake.bar.writes_to(ctrl2);
  CHECK(ctrl_writes.size() == 2 && (ctrl_writes[0] & 0x1010u) == 0x1000u && (ctrl_writes[1] & 3u) == 0);
  CHECK(engine.stop_dma(core, saved) == NvEvoStatus::Ok);
  CHECK((fake.bar.peek(ctrl0) & 0x1000u) == 0);   // the core keeps bit 12 clear

  // A channel that never starts or stops.
  const NvEvoChannelId overlay = channel(c, NvEvoChannelKind::Overlay, 0);
  fake.stick_channel(overlay.ctrl);
  CHECK(engine.start_dma(overlay, 0x1000, NvEvoMemory::Vram, 0) == NvEvoStatus::Timeout);
  // The failed start leaves the channel off and its exception interrupt disabled.
  CHECK((fake.bar.peek(ctrl0 + overlay.ctrl * 0x10) & 0x13u) == 0);
  if (evo1) CHECK((fake.bar.peek(0x610028) & (0x00010001u << overlay.ctrl)) == 0);
  else CHECK((fake.bar.peek(0x6100a0) & (1u << overlay.ctrl)) == 0);
  CHECK(engine.stop_dma(overlay, saved) == NvEvoStatus::Timeout);
  // Arguments a DMA start refuses.
  CHECK(engine.start_dma(base, 0x1800, NvEvoMemory::Vram, 0) == NvEvoStatus::BadArgument);
  CHECK(engine.start_dma(base, 0x1000, NvEvoMemory::Vm, 0) == NvEvoStatus::BadArgument);
  CHECK(engine.start_dma(base, 0x1000, NvEvoMemory::Vram, 0x1000) == NvEvoStatus::BadArgument);
  CHECK(engine.start_dma(base, 1ull << 40, NvEvoMemory::Vram, 0) == NvEvoStatus::BadArgument);

  // PIO cursor: EVO1 resets with 0x2000 first; EVO2 writes 1 only.
  const NvEvoChannelId cursor = channel(c, NvEvoChannelKind::Cursor, 1);
  const uint32_t cctrl = ctrl0 + cursor.ctrl * 0x10;
  CHECK(engine.start_dma(cursor, 0x1000, NvEvoMemory::Vram, 0) == NvEvoStatus::BadArgument);
  fake.bar.clear_log();
  CHECK(engine.start_pio(cursor) == NvEvoStatus::Ok);
  if (evo1) CHECK(fake.bar.wrote_exactly({{cctrl, 0x2000}, {cctrl, 1}}));
  else CHECK(fake.bar.wrote_in_order({{cctrl, 1}}) && fake.bar.writes_to(cctrl).size() == 1);
  CHECK((fake.bar.peek(cctrl) & 0x30000u) == 0x10000u);
  const uint32_t pos[1] = {0x00200010};
  const NvEvoUserArea area = nv_evo_user_area(c, cursor);
  CHECK(engine.pio_write(cursor, 0x84, ArrayView<const uint32_t>(pos)) == NvEvoStatus::Ok);
  CHECK(fake.bar.peek(area.offset + 0x84) == 0x00200010);
  CHECK(engine.pio_write(cursor, 0x1000, ArrayView<const uint32_t>(pos)) == NvEvoStatus::BadArgument);
  CHECK(engine.pio_write(cursor, 0x86, ArrayView<const uint32_t>(pos)) == NvEvoStatus::BadArgument);
  CHECK(engine.pio_write(base, 0x84, ArrayView<const uint32_t>(pos)) == NvEvoStatus::BadArgument);
  fake.pio_free = 0;
  const uint64_t t0 = fake.time.now_us();
  CHECK(engine.pio_write(cursor, 0x84, ArrayView<const uint32_t>(pos)) == NvEvoStatus::Timeout);
  CHECK(fake.time.now_us() - t0 >= NvEvoEngine::kPioFreeTimeoutUs && fake.time.now_us() - t0 < NvEvoEngine::kTimeoutUs);
  fake.pio_free = 0x3f;
  CHECK(engine.stop_pio(cursor) == NvEvoStatus::Ok && (fake.bar.peek(cctrl) & 0x30001u) == 0);
  CHECK(engine.stop_pio(base) == NvEvoStatus::BadArgument);
  fake.stick_channel(cursor.ctrl);
  CHECK(engine.start_pio(cursor) == NvEvoStatus::Timeout);

  // Awaken on and off.
  fake.bar.clear_log();
  engine.set_awaken(base, true);
  const uint32_t awaken_status = evo1 ? 0x610020u : 0x61008cu;
  const uint32_t awaken_enable = evo1 ? 0x610028u : 0x610090u;
  CHECK(fake.bar.wrote_in_order({{awaken_status, 1u << base.ctrl}}));
  CHECK(fake.bar.peek(awaken_enable) & (1u << base.ctrl));
  engine.set_awaken(base, false);
  CHECK(!(fake.bar.peek(awaken_enable) & (1u << base.ctrl)));
  if (evo1) {
    fake.bar.clear_log();
    engine.set_awaken(cursor, true);   // PIO channels have no awaken bit on EVO1
    CHECK(fake.bar.write_count() == 0);
  }

  fake.bar.set_dead(true);
  CHECK(engine.stop_dma(base, saved) == NvEvoStatus::DeviceLost && saved == 0);
  fake.bar.set_dead(false);
  CHECK(engine.pio_write(cursor, 0x84, ArrayView<const uint32_t>(pos)) == NvEvoStatus::Ok);
  fake.bar.set_dead(true);
  CHECK(engine.pio_write(cursor, 0x84, ArrayView<const uint32_t>(pos)) == NvEvoStatus::DeviceLost);
  CHECK(clean(fake));
}

void nvd_channels() {
  const NvEvoChip c = chip(0x172);
  FakeNvEvoDisplay fake(c);
  fake.bar.poke(0x610060, 0x00000f0fu);
  fake.bar.poke(0x610064, 0xffu);
  NvEvoEngine engine(c, fake.bar, fake.time);
  CHECK(engine.init({0x10000, NvEvoMemory::Vram, false}) == NvEvoStatus::Ok);
  const NvEvoChannelId core = channel(c, NvEvoChannelKind::Core, 0);
  fake.bar.clear_log();
  CHECK(engine.start_dma(core, 0x1234567000ull, NvEvoMemory::SysNonCoherent, 0) == NvEvoStatus::Ok);
  CHECK(fake.bar.wrote_in_order({{0x611dac, 1}, {0x610b24, 0x12345672u}, {0x610b20, 0}, {0x610b28, 1}, {0x610b2c, 0x40}, {0x6104e0, 0x10},
                                 {0x680000, 0}, {0x6104e0, 0x13}}));
  CHECK(fake.bar.peek(0x610630) == 0xb0000);
  // A push word above 32 bits.
  const NvEvoChannelId window = channel(c, NvEvoChannelKind::Window, 5);
  CHECK(engine.start_dma(window, 0x7ff000000000ull, NvEvoMemory::Vram, 0) == NvEvoStatus::Ok);
  CHECK(fake.bar.peek(0x610b24 + 6 * 0x10) == 0xf0000001u && fake.bar.peek(0x610b20 + 6 * 0x10) == 0x7f);
  CHECK(fake.bar.peek(0x611da4) & (1u << 5));
  CHECK(fake.bar.peek(0x610664 + 5 * 4) == 0x40000);
  const NvEvoChannelId wimm = channel(c, NvEvoChannelKind::WindowImm, 5);
  CHECK(engine.start_dma(wimm, 0x3000, NvEvoMemory::Vram, 0) == NvEvoStatus::Ok);
  CHECK(fake.bar.peek(0x611da8) & (1u << 5));
  uint32_t saved = 0;
  fake.bar.poke(0x690000 + 5 * 0x1000, 0x40);
  fake.bar.clear_log();
  CHECK(engine.stop_dma(window, saved) == NvEvoStatus::Ok && saved == 0x40);
  CHECK(fake.bar.wrote_exactly({{0x6104e0 + 6 * 4, 0x3}, {0x6104e0 + 6 * 4, 0x1}}));
  CHECK(fake.bar.peek(0x610664 + 5 * 4) == 0);
  // Cursor: write 1, idle at state 4 (bits 18:16); stop sets bit 4, waits, clears bit 0.
  const NvEvoChannelId cursor = channel(c, NvEvoChannelKind::Cursor, 2);
  fake.bar.clear_log();
  CHECK(engine.start_pio(cursor) == NvEvoStatus::Ok);
  CHECK(fake.bar.wrote_in_order({{0x611dac, 0x40001}, {0x6104e0 + 75 * 4, 1}}));
  CHECK(fake.bar.peek(0x610664 + 74 * 4) == 0x40000);
  const uint32_t pos[1] = {0x00100010};
  CHECK(engine.pio_write(cursor, 0x208, ArrayView<const uint32_t>(pos)) == NvEvoStatus::Ok);
  CHECK(fake.bar.peek(0x690000 + 74 * 0x1000 + 0x208) == 0x00100010);
  fake.bar.clear_log();
  CHECK(engine.stop_pio(cursor) == NvEvoStatus::Ok);
  CHECK(fake.bar.wrote_exactly({{0x6104e0 + 75 * 4, 0x11}, {0x6104e0 + 75 * 4, 0x10}}));
  // Timeouts.
  const NvEvoChannelId stuck = channel(c, NvEvoChannelKind::Window, 7);
  fake.stick_channel(stuck.ctrl);
  CHECK(engine.start_dma(stuck, 0x1000, NvEvoMemory::Vram, 0) == NvEvoStatus::Timeout);
  CHECK((fake.bar.peek(0x6104e0 + stuck.ctrl * 4) & 0x13u) == 0 && (fake.bar.peek(0x611da4) & (1u << 7)) == 0);
  CHECK(engine.stop_dma(stuck, saved) == NvEvoStatus::Timeout);
  fake.stick_channel(cursor.ctrl);
  CHECK(engine.start_pio(cursor) == NvEvoStatus::Timeout);
  CHECK((fake.bar.peek(0x6104e0 + 75 * 4) & 1u) == 0 && (fake.bar.peek(0x611dac) & (1u << 18)) == 0);
  CHECK(engine.start_dma(window, 1ull << 47, NvEvoMemory::Vram, 0) == NvEvoStatus::BadArgument);
  CHECK(clean(fake));
}

// A core channel brought up as 7.5 does it: instance block with the SYNCBUF ctxdma bound for the core, the channel started, the notifier
// handle sent through the push buffer and decoded by the model.
void core_end_to_end(uint32_t chipset, uint32_t notifier_method) {
  const NvEvoChip c = chip(chipset);
  FakeNvEvoDisplay fake(c);
  fake.bar.poke(0x610060, 0x00000101u);
  fake.bar.poke(0x612004, 0x00000101u);
  std::vector<uint32_t> instance(kNvEvoInstanceBytes / 4, 0);
  NvEvoInstance inst(c, ArrayView<uint32_t>(instance.data(), instance.size()));
  CHECK(inst.reset() == NvEvoStatus::Ok);
  NvEvoCtxDma sync;
  sync.start = 0x200000;
  sync.limit = 0x200fff;
  uint32_t object = 0;
  CHECK(inst.create_ctxdma(sync, object) == NvEvoStatus::Ok);
  CHECK(inst.bind(kNvEvoHandleSyncBuffer, 0, object) == NvEvoStatus::Ok);

  NvEvoEngine engine(c, fake.bar, fake.time);
  CHECK(engine.init({0x10000, NvEvoMemory::Vram, false}) == NvEvoStatus::Ok);
  const NvEvoChannelId core = channel(c, NvEvoChannelKind::Core, 0);
  const NvEvoUserArea area = nv_evo_user_area(c, core);
  std::vector<uint32_t> ring(1024, 0);
  fake.attach_ring(area.offset, ArrayView<const uint32_t>(ring.data(), ring.size()));
  CHECK(engine.start_dma(core, 0x300000, NvEvoMemory::Vram, 0) == NvEvoStatus::Ok);
  NvEvoPushBuffer push(c, fake.bar, fake.time, area, ArrayView<uint32_t>(ring.data(), ring.size()), NvEvoMemory::Vram);
  push.restart(0);
  CHECK(push.method(notifier_method, kNvEvoHandleSyncBuffer) == NvEvoStatus::Ok);
  CHECK(push.kick() == NvEvoStatus::Ok);
  bool found = false;
  CHECK(fake.method_value(area.offset, notifier_method, &found) == kNvEvoHandleSyncBuffer && found);
  CHECK(fake.decode_errors.empty());
  uint32_t saved = 0;
  CHECK(engine.stop_dma(core, saved) == NvEvoStatus::Ok && saved == push.put_bytes());
  CHECK(clean(fake));
}

}  // namespace

int main() {
  evo1_init();
  init_failures();
  evo2_init();
  nvd_init(0x140);
  nvd_init(0x162);
  evo_channels(0x50);
  evo_channels(0xd9);
  evo_channels(0x136);
  nvd_channels();
  core_end_to_end(0x94, evo::c887d::SetContextDmaNotifier::offset());
  core_end_to_end(0xe4, evo::c917d::SetContextDmaNotifier::offset());
  core_end_to_end(0x140, nvd::cc37d::SetContextDmaNotifier::offset());
  if (g_failed) {
    printf("NvEvoEngineTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoEngineTest: all passed\n");
  return 0;
}
