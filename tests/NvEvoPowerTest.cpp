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

// Power management of the NvEvo unit (DisplayEvo.md section 15): DPMS off and on of a DP eDP panel on a SOR (backlight saved and restored,
// DP script 4, SOR power, panel power) and of a DAC, the steps that still run after a failure, NV04 and GSP-RM; suspend and resume of an
// NVDisplay engine against the display model of tests/FakeNvEvoDisplay.hpp (stop order, saved PUT, interrupts off, the instance block
// rebuilt when VRAM was lost, channels restarted at their PUT or at 0), and an EVO2 channel that never goes idle.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvEvoBios.hpp"
#include "FakeNvEvoDisplay.hpp"
#include "FakeNvEvoDpSink.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPower.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeDriverTime;
using drivertest::FakeNvEvoDisplay;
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

NvEvoChannelId channel(const NvEvoChip& c, NvEvoChannelKind kind, uint32_t index) {
  NvEvoChannelId id;
  if (nv_evo_channel(c, kind, index, id) != NvEvoStatus::Ok) ++g_failed;
  return id;
}

// A GM107 eDP panel on SOR 0: backlight PWM, DP link, PANEL_POWER on GPIO 3.
struct Panel {
  Panel()
      : bar("bar0", 0x1000000),
        c(chip(0x117)),
        outputs(bar, time, c),
        gpio(bar, c),
        panel(gpio, bios, time),
        backlight(bar, c, 0),
        sor(bar, time, c),
        trainer(sor, sink, bios, time),
        dpms(outputs) {
    for (uint32_t i = 0; i < 8; ++i) {
      bar.define(0x61c034 + i * 0x800).self_clearing(0x80000000u);
      bar.define(0x61c004 + i * 0x800).self_clearing(0x80000000u).reset_value(1);
      bar.define(0x61a004 + i * 0x800).self_clearing(0x80000000u);
    }
    bar.poke(0x61c080, 1000);
    bar.poke(0x61c084, 0xc0000000u | 400u);
    bios.gpio(3, gpio_function::kPanelPower, 0, 1);
    out.type = NvEvoOrType::Sor;
    out.index = 0;
    out.dp = &trainer;
    out.dp_key.or_index = 0;
    out.dp_key.link = 1;
    out.backlight = &backlight;
    out.panel = &panel;
  }
  RegisterModel bar;
  FakeDriverTime time;
  NvEvoChip c;
  nvevotest::FakeNvEvoBios bios;
  nvevotest::FakeNvEvoDpSink sink;
  NvEvoOutputs outputs;
  NvEvoGpio gpio;
  NvEvoPanelPower panel;
  NvEvoBacklight backlight;
  NvEvoDpSor sor;
  NvEvoDpTrainer trainer;
  NvEvoDpms dpms;
  NvEvoDpmsOutput out;
};

void dpms() {
  {
    Panel p;
    CHECK(p.panel.on() == NvEvoStatus::Ok && p.panel.driver_turned_on());
    p.bar.clear_log();
    p.bios.calls_.clear();
    CHECK(p.dpms.off(p.out) == NvEvoStatus::Ok);
    // Backlight to 0 first (level 40 saved), DP script 4, the SOR's normal state off, the panel supply off last.
    CHECK(p.dpms.saved_backlight() == 40 && p.bar.peek(0x61c084) == 0xc0000000u);
    CHECK(p.bios.calls_ == (std::vector<std::string>{"dp script4 out0 or0 link1"}));
    CHECK(p.bar.writes_to(0x61c004) == std::vector<uint64_t>{0x80000000u});
    CHECK(!p.panel.driver_turned_on());
    const auto& w = p.bar.writes();
    size_t bl = w.size(), pw = w.size(), gp = w.size();
    for (size_t i = 0; i < w.size(); ++i) {
      if (w[i].offset == 0x61c084 && bl == w.size()) bl = i;
      if (w[i].offset == 0x61c004 && pw == w.size()) pw = i;
      if (w[i].offset == 0xd604) gp = i;
    }
    CHECK(bl < pw && pw < gp && gp < w.size());
    // On: panel power (300 ms), the SOR on, the backlight back to 40. The link is the mode set's.
    const uint64_t t0 = p.time.total_delay_us();
    p.bios.calls_.clear();
    CHECK(p.dpms.on(p.out) == NvEvoStatus::Ok && p.panel.driver_turned_on() && p.time.total_delay_us() - t0 >= 300'000);
    CHECK(p.bar.writes_to(0x61c004).back() == 0x80000001u && p.bar.peek(0x61c084) == (0xc0000000u | 400u) && p.bios.calls_.empty());
  }
  // A failing step does not stop the others: the SOR never finishes, the panel is still turned off; the first failure is returned.
  {
    Panel p;
    CHECK(p.panel.on() == NvEvoStatus::Ok);
    p.bar.poke(0x61c030, 1u << 28);
    CHECK(p.dpms.off(p.out) == NvEvoStatus::Timeout && !p.panel.driver_turned_on() && p.bar.peek(0x61c084) == 0xc0000000u);
    CHECK(p.dpms.on(p.out) == NvEvoStatus::Timeout && p.bar.peek(0x61c084) == 0xc0000000u);   // stops at the SOR: backlight still off
    // A backlight without a period: the others still run, Unsupported comes back.
    p.bar.poke(0x61c030, 0);
    p.bar.poke(0x61c080, 0);
    p.bios.calls_.clear();
    CHECK(p.dpms.off(p.out) == NvEvoStatus::Unsupported && p.bios.calls_.size() == 1);
  }
  // A DAC: power down, data, vsync and hsync off; on: all on. No DACs on NVDisplay; NV04 is nv_evo_nv04_dpms.
  {
    Panel p;
    NvEvoDpmsOutput dac;
    dac.type = NvEvoOrType::Dac;
    dac.index = 1;
    CHECK(p.dpms.off(dac) == NvEvoStatus::Ok && p.bar.writes_to(0x61a804) == std::vector<uint64_t>{0x80000055u});
    CHECK(p.dpms.on(dac) == NvEvoStatus::Ok && p.bar.writes_to(0x61a804).back() == 0x80000000u);
    RegisterModel bar("bar0", 0x1000000);
    FakeDriverTime time;
    NvEvoOutputs nvd(bar, time, chip(0x172));
    NvEvoDpms d(nvd);
    CHECK(d.off(dac) == NvEvoStatus::Unsupported && d.on(dac) == NvEvoStatus::Unsupported);
    NvEvoOutputs nv04(bar, time, chip(0x44));
    NvEvoDpms d04(nv04);
    CHECK(d04.off(p.out) == NvEvoStatus::Unsupported && d04.on(p.out) == NvEvoStatus::Unsupported);
    NvEvoOutputs gsp(bar, time, chip(0x172), true);
    NvEvoDpms dg(gsp);
    NvEvoDpmsOutput sor;
    CHECK(dg.off(sor) == NvEvoStatus::GspOwned && dg.on(sor) == NvEvoStatus::GspOwned && bar.writes().empty());
  }
}

void suspend_resume() {
  const NvEvoChip c = chip(0x172);
  FakeNvEvoDisplay fake(c);
  fake.bar.poke(0x610060, 0x00000f0fu);
  fake.bar.poke(0x610064, 0xffu);
  NvEvoEngine engine(c, fake.bar, fake.time);
  NvEvoPowerState power(engine, c);
  NvEvoChannelSave ch[3];
  ch[0].id = channel(c, NvEvoChannelKind::Core, 0);
  ch[0].push_address = 0x1234567000ull;
  ch[0].push_memory = NvEvoMemory::SysNonCoherent;
  ch[1].id = channel(c, NvEvoChannelKind::Window, 5);
  ch[1].push_address = 0x200000;
  ch[1].push_memory = NvEvoMemory::Vram;
  ch[2].id = channel(c, NvEvoChannelKind::Cursor, 2);
  CHECK(power.suspend(ArrayView<NvEvoChannelSave>(ch, 3)) == NvEvoStatus::BadArgument);   // engine not up

  const NvEvoInitParams params{0x10000, NvEvoMemory::Vram, false};
  CHECK(engine.init(params) == NvEvoStatus::Ok);
  for (NvEvoChannelSave& s : ch) {
    const NvEvoStatus st = nv_evo_channel_is_pio(c.family, s.id.kind) ? engine.start_pio(s.id)
                                                                       : engine.start_dma(s.id, s.push_address, s.push_memory, 0);
    CHECK(st == NvEvoStatus::Ok);
    s.running = true;
  }
  // The engine consumed the push buffers up to these PUTs (GET = PUT).
  fake.restart_at(0x680000, 0x80);
  fake.restart_at(0x690000 + 5 * 0x1000, 0x40);
  fake.bar.poke(0x680000, 0x80);
  fake.bar.poke(0x690000 + 5 * 0x1000, 0x40);
  fake.bar.clear_log();
  CHECK(power.suspend(ArrayView<NvEvoChannelSave>(ch, 3)) == NvEvoStatus::Ok && power.suspended() && !engine.initialized());
  // Cursor, then window, then core; PUT kept; every channel marked for restart.
  const auto& w = fake.bar.writes();
  size_t cur = w.size(), win = w.size(), core = w.size();
  for (size_t i = 0; i < w.size(); ++i) {
    if (w[i].offset == 0x6104e0 + 75 * 4 && cur == w.size()) cur = i;
    if (w[i].offset == 0x6104e0 + 6 * 4 && win == w.size()) win = i;
    if (w[i].offset == 0x6104e0 && core == w.size()) core = i;
  }
  CHECK(cur < win && win < core && core < w.size());
  CHECK(ch[0].put == 0x80 && ch[1].put == 0x40 && !ch[0].running && ch[0].restart && ch[1].restart && ch[2].restart);
  CHECK(fake.bar.peek(0x610630) == 0 && fake.bar.peek(0x610664 + 5 * 4) == 0 && fake.bar.peek(0x610664 + 74 * 4) == 0);

  // Resume with VRAM lost: the instance block is written again, the core (system memory) restarts at its PUT, the window (VRAM) at 0.
  std::vector<uint32_t> block(16384, 0xdeadbeefu);
  NvEvoInstance instance(c, ArrayView<uint32_t>(block.data(), block.size()));
  const uint32_t users[2] = {ch[0].id.user, ch[1].id.user};
  NvEvoResumeObject fb;
  fb.dma = nv_evo_framebuffer_ctxdma(c, 1ull << 30, 0);
  fb.handle = 0xf0000000u;
  fb.users = ArrayView<const uint32_t>(users, 2);
  fake.bar.clear_log();
  CHECK(power.resume(params, false, &instance, ArrayView<const NvEvoResumeObject>(&fb, 1), ArrayView<NvEvoChannelSave>(ch, 3)) == NvEvoStatus::Ok);
  CHECK(engine.initialized() && !power.suspended());
  CHECK(instance.lookup(fb.handle, users[0]).has_value() && instance.lookup(fb.handle, users[1]).has_value() && instance.used_bytes() > 0);
  CHECK(!ch[0].fresh_push && ch[1].fresh_push && !ch[2].fresh_push && ch[0].running && ch[1].running && ch[2].running && !ch[1].restart);
  CHECK(fake.bar.writes_to(0x680000) == std::vector<uint64_t>{0x80} && fake.bar.writes_to(0x690000 + 5 * 0x1000) == std::vector<uint64_t>{0});
  CHECK(fake.bar.peek(0x610630) == 0xb0000 && fake.bar.peek(0x610664 + 5 * 4) == 0x40000 && fake.bar.peek(0x610664 + 74 * 4) == 0x40000);

  // VRAM kept: nothing rebuilt, the window restarts at its PUT too. A channel that was not running stays stopped.
  fake.restart_at(0x690000 + 5 * 0x1000, 0x44);
  fake.bar.poke(0x690000 + 5 * 0x1000, 0x44);
  ch[2].running = false;
  CHECK(power.suspend(ArrayView<NvEvoChannelSave>(ch, 3)) == NvEvoStatus::Ok && !ch[2].restart);
  const uint32_t used = instance.used_bytes();
  fake.bar.clear_log();
  CHECK(power.resume(params, true, &instance, ArrayView<const NvEvoResumeObject>(&fb, 1), ArrayView<NvEvoChannelSave>(ch, 3)) == NvEvoStatus::Ok);
  CHECK(instance.used_bytes() == used && !ch[1].fresh_push && fake.bar.writes_to(0x690000 + 5 * 0x1000) == std::vector<uint64_t>{0x44});
  CHECK(!ch[2].running && fake.bar.writes_to(0x6104e0 + 75 * 4).empty());

  // Failures: objects but no instance block; an object that does not fit; GSP-RM brings the engine up itself; NV04.
  CHECK(power.suspend(ArrayView<NvEvoChannelSave>(ch, 3)) == NvEvoStatus::Ok);
  CHECK(power.resume(params, false, nullptr, ArrayView<const NvEvoResumeObject>(&fb, 1), ArrayView<NvEvoChannelSave>(ch, 3)) ==
        NvEvoStatus::BadArgument);
  NvEvoInstance small(c, ArrayView<uint32_t>(block.data(), 16));
  CHECK(power.resume(params, false, &small, ArrayView<const NvEvoResumeObject>(&fb, 1), ArrayView<NvEvoChannelSave>(ch, 3)) ==
        NvEvoStatus::BadArgument);
  CHECK(power.resume({0x10000, NvEvoMemory::Vram, true}, false, nullptr, ArrayView<const NvEvoResumeObject>(), ArrayView<NvEvoChannelSave>(ch, 3)) ==
        NvEvoStatus::GspOwned);
  CHECK(power.suspended() && ch[0].restart);
  const NvEvoChip nv04 = chip(0x44);
  FakeNvEvoDisplay f04(nv04);
  NvEvoEngine e04(nv04, f04.bar, f04.time);
  NvEvoPowerState p04(e04, nv04);
  CHECK(p04.suspend(ArrayView<NvEvoChannelSave>(ch, 3)) == NvEvoStatus::Unsupported &&
        p04.resume(params, true, nullptr, ArrayView<const NvEvoResumeObject>(), ArrayView<NvEvoChannelSave>(ch, 3)) == NvEvoStatus::Unsupported);
}

// EVO2 (GF119): a base channel that never goes idle times out; the core is still stopped and interrupts go off.
void evo_stuck() {
  const NvEvoChip c = chip(0xd9);
  FakeNvEvoDisplay fake(c);
  fake.bar.poke(0x612004, 0x00000f0fu);
  NvEvoEngine engine(c, fake.bar, fake.time);
  NvEvoPowerState power(engine, c);
  CHECK(engine.init({0x10000, NvEvoMemory::Vram, false}) == NvEvoStatus::Ok);
  NvEvoChannelSave ch[2];
  ch[0].id = channel(c, NvEvoChannelKind::Core, 0);
  ch[0].push_address = 0x12345000;
  ch[0].push_memory = NvEvoMemory::SysCoherent;
  ch[1].id = channel(c, NvEvoChannelKind::Base, 1);
  ch[1].push_address = 0x80000;
  for (NvEvoChannelSave& s : ch) {
    CHECK(engine.start_dma(s.id, s.push_address, s.push_memory, 0) == NvEvoStatus::Ok);
    s.running = true;
  }
  fake.stick_channel(ch[1].id.ctrl);
  CHECK(power.suspend(ArrayView<NvEvoChannelSave>(ch, 2)) == NvEvoStatus::Timeout);
  CHECK(!ch[0].running && !ch[1].running && ch[1].restart && !engine.initialized());
  CHECK((fake.bar.peek(0x610490) & 3u) == 0);   // the core was stopped after the stuck base
}

}  // namespace

int main() {
  dpms();
  suspend_resume();
  evo_stuck();
  if (g_failed) {
    printf("NvEvoPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoPowerTest: all passed\n");
  return 0;
}
