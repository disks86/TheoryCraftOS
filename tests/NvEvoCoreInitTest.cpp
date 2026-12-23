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

// Core bring-up of the NvEvo unit (DisplayEvo.md 7.5 steps 4 and 5, 5.10, 9.4): the core init methods of EVO, GV100, TU102+ and GB202
// (notifier ctxdma or address, window format and usage bounds, physical windows, head usage bounds, tiles), sent through a push buffer to
// the engine model; the capability read through GET_CAPABILITIES against a model of the engine filling the core notifier (NOTIFIER_1,
// NOTIFIER_2, NOTIFIER_3 with and without the split LVDS clock), its 2 s timeout and the rejected requests; the NVDisplay capability area.
#include <stdio.h>
#include <vector>
#include "FakeNvEvoDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreInit.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeNvEvoDisplay;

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

bool has(const NvEvoMethodList& l, uint32_t offset, uint32_t want) {
  uint32_t v = 0;
  return l.find(offset, v) && v == want;
}

void init_methods() {
  NvEvoMethodList l;
  NvEvoCoreInitParams p;
  // EVO: the SYNCBUF ctxdma only.
  for (const uint32_t chipset : {0x50u, 0x94u, 0xd9u, 0x132u}) {
    l.clear();
    CHECK(nv_evo_core_init_methods(chip(chipset), p, l) == NvEvoStatus::Ok && l.size() == 1 && has(l, 0x88, 0xf0000000u));
  }
  // GV100: the notifier ctxdma, then per window FORMAT (RGB 1/2/4/8 and YUV 4:2:2), ROTATED 0, USAGE (0x7fff, ILUT 1025, 2 taps).
  l.clear();
  CHECK(nv_evo_core_init_methods(chip(0x140), p, l) == NvEvoStatus::Ok && l.size() == 1 + 8 * 3);
  CHECK(l.offsets()[0] == 0x208 && l.data()[0] == 0xf0000000u);
  CHECK(has(l, 0x1004, 0x1f) && has(l, 0x1008, 0) && has(l, 0x1010, 0x127fffu) && has(l, 0x1384, 0x1f) && has(l, 0x1390, 0x127fffu));
  // TU102 and AD102: no YUV, ILUT allowed (bit 16); a window mask of the resources.
  l.clear();
  p.window_mask = 0x30;
  CHECK(nv_evo_core_init_methods(chip(0x162), p, l) == NvEvoStatus::Ok && l.size() == 1 + 2 * 3);
  CHECK(has(l, 0x1204, 0xf) && has(l, 0x1210, 0x117fffu) && has(l, 0x1284, 0xf));
  l.clear();
  p.window_mask = 0x80000000u;
  CHECK(nv_evo_core_init_methods(chip(0x192), p, l) == NvEvoStatus::Ok && has(l, 0x1f84, 0xf) && has(l, 0x1f90, 0x117fffu));
  // GB202: the notifier address, the windows with WINDOW_SET_PHYSICAL, then per head usage bounds, tile mask and tile size.
  l.clear();
  p.window_mask = 0xff;
  p.head_mask = 0xf;
  p.notifier = {0, 0x3'4000'0000ull, surface_target::kVram};
  CHECK(nv_evo_core_init_methods(chip(0x1a2), p, l) == NvEvoStatus::Ok && l.size() == 2 + 8 * 4 + 4 * 3);
  CHECK(has(l, 0x260, 3) && has(l, 0x264, 0x40000005u) && has(l, 0x1014, 1) && has(l, 0x1394, 0x80));
  CHECK(has(l, 0x2030, 0x1114u) && has(l, 0x2030 + 3 * 0x800, 0x1114u) && has(l, 0x2060, 1) && has(l, 0x2060 + 3 * 0x800, 8) && has(l, 0x6000, 0) &&
        has(l, 0x6600, 0));
  // Rejected: an unaligned or mistargeted GB202 notifier, a GB202 head above 7, NV04; a full list.
  p.notifier.offset = 0x8;
  CHECK(nv_evo_core_init_methods(chip(0x1a2), p, l) == NvEvoStatus::BadArgument);
  p.notifier = {0, 0, 4};
  CHECK(nv_evo_core_init_methods(chip(0x1a2), p, l) == NvEvoStatus::BadArgument);
  p.notifier = {0, 0, surface_target::kVram};
  p.head_mask = 0x100;
  CHECK(nv_evo_core_init_methods(chip(0x1a2), p, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_core_init_methods(chip(0x40), NvEvoCoreInitParams{}, l) == NvEvoStatus::Unsupported);
  NvEvoMethodList full;
  for (uint32_t i = 0; i < NvEvoMethodList::kCapacity - 3; ++i) CHECK(full.add(0x4000 + i * 4, 0) == NvEvoStatus::Ok);
  CHECK(nv_evo_core_init_methods(chip(0x140), NvEvoCoreInitParams{}, full) == NvEvoStatus::NoSpace);
}

struct Bench {
  explicit Bench(uint32_t chipset)
      : c(chip(chipset)), fake(c), ring(1024, 0xcccccccc), user{c.family == NvEvoFamily::NvDisplay ? 0x680000u : 0x640000u, 0x1000},
        push(c, fake.bar, fake.time, user, ArrayView<uint32_t>(ring.data(), ring.size()), NvEvoMemory::SysCoherent), sync(0x400, 0xffffffffu) {
    fake.attach_ring(user.offset, ArrayView<const uint32_t>(ring.data(), ring.size()));
  }
  ArrayView<uint32_t> notifier() { return ArrayView<uint32_t>(sync.data(), sync.size()); }
  NvEvoChip c;
  FakeNvEvoDisplay fake;
  std::vector<uint32_t> ring;
  NvEvoUserArea user;
  NvEvoPushBuffer push;
  std::vector<uint32_t> sync;   // the sync buffer; the core notifier at 0
};

void init_sent() {
  Bench b(0x140);
  CHECK(nv_evo_core_init(b.c, NvEvoCoreInitParams{}, b.push) == NvEvoStatus::Ok && b.fake.decode_errors.empty());
  const auto& m = b.fake.methods(b.user.offset);
  CHECK(m.size() == 25 && m[0].method == 0x208 && m[0].data == 0xf0000000u && b.fake.method_value(b.user.offset, 0x1390) == 0x127fffu);
  Bench e(0x50);
  CHECK(nv_evo_core_init(e.c, NvEvoCoreInitParams{}, e.push) == NvEvoStatus::Ok && e.fake.method_value(e.user.offset, 0x88) == 0xf0000000u);
  CHECK(nv_evo_core_init(chip(0x40), NvEvoCoreInitParams{}, e.push) == NvEvoStatus::Unsupported);
}

// A model of GET_CAPABILITIES (written from 7.5 step 5 and 9.4): the notifier control seen last decides where the engine writes; with
// NOTIFY enabled, GET_CAPABILITIES fills `words` into the notifier `delay_us` later and sets DONE in the capability word.
struct CapsModel {
  CapsModel(Bench& b, uint32_t done_word, std::vector<std::pair<uint32_t, uint32_t>> words, uint64_t delay_us)
      : bench(b), done(done_word), fill(std::move(words)), delay(delay_us) {
    b.fake.on_method = [this](uint32_t, uint32_t method, uint32_t data) {
      if (method == 0x84) {
        notify = (data >> 31) != 0;
        offset = data & 0xffcu;
        controls.push_back(data);
      } else if (method == 0x8c) {
        cleared_before = bench.sync[done] == 0;
        if (!notify || respond == false) return;
        bench.fake.time.at(delay, [this] {
          for (const auto& w : fill) bench.sync[offset / 4 + w.first] = w.second;
          bench.sync[offset / 4 + done] |= 1;
        });
      }
    };
  }
  Bench& bench;
  uint32_t done;
  std::vector<std::pair<uint32_t, uint32_t>> fill;
  uint64_t delay;
  bool notify = false, respond = true, cleared_before = false;
  uint32_t offset = 0;
  std::vector<uint32_t> controls;
};

void caps_evo() {
  // NV50 (NOTIFIER_1): DONE and NVM in word 1; SOR 0 LVDS 18 + TMDS A, SOR 1 dual TMDS; heads 0 and 1 usable.
  {
    Bench b(0x50);
    CapsModel model(b, 1, {{1, 0x4}, {8, 0x11}, {9, 0x80}, {13, 1}, {17, 1}}, 300);
    NvEvoCaps caps;
    const uint64_t start = b.fake.time.now_us();
    CHECK(nv_evo_read_caps(b.c, b.push, b.notifier(), b.fake.time, caps) == NvEvoStatus::Ok);
    CHECK(b.fake.time.now_us() - start >= 300 && model.cleared_before);
    CHECK(model.controls.size() == 2 && model.controls[0] == 0x80000000u && model.controls[1] == 0);
    const auto& m = b.fake.methods(b.user.offset);
    CHECK(m.size() == 3 && m[0].method == 0x84 && m[1].method == 0x8c && m[1].data == 0 && m[2].method == 0x84);
    CHECK(caps.sors == 2 && caps.sor[0].lvds18 && caps.sor[0].tmds_a && !caps.sor[0].tmds_b && caps.sor[1].dual_tmds && !caps.sor[1].dp_a);
    CHECK(caps.head_mask == 3 && caps.nvm_usable4iso && !caps.vm_usable4iso);
  }
  // G94 (887d, NOTIFIER_2): SOR 3 at word 23 with DP A.
  {
    Bench b(0x94);
    CapsModel model(b, 1, {{21, 0}, {23, 1u << 10 | 1u << 4}}, 10);
    NvEvoCaps caps;
    CHECK(nv_evo_read_caps(b.c, b.push, b.notifier(), b.fake.time, caps) == NvEvoStatus::Ok);
    CHECK(caps.sors == 8 && caps.sor[3].dp_a && caps.sor[3].tmds_a && !caps.sor[3].dp_b && !caps.sor[2].dp_a && caps.head_mask == 0);
  }
  // GK104 (917d, NOTIFIER_3): DONE in CAPABILITIES_4; SOR 1 DP A + interlace with its clocks (one TMDS/LVDS maximum); head 1 PCLK_MAX.
  {
    Bench b(0xe4);
    CapsModel model(b, 4, {{4, 0x2}, {22, 1u << 24 | 1u << 26 | 1u << 8}, {23, 0x36 | 0x3c << 16 | 0x11u << 24}, {0x40, 0x85}}, 10);
    NvEvoCaps caps;
    CHECK(nv_evo_read_caps(b.c, b.push, b.notifier(), b.fake.time, caps) == NvEvoStatus::Ok);
    CHECK(caps.sor[1].dp_a && caps.sor[1].dp_interlace && caps.sor[1].tmds_a && !caps.sor[1].dp_b && caps.vm_usable4iso);
    CHECK(caps.sor[1].dp_clk_max == 0x36 && caps.sor[1].tmds_clk_max == 0x3c && caps.sor[1].lvds_clk_max == 0x3c && caps.head_clk_max[1] == 0x85);
  }
  // GP102 (987d): LVDS maximum in bits 31:24.
  {
    Bench b(0x132);
    CapsModel model(b, 4, {{23, 0x36 | 0x3c << 16 | 0x11u << 24}}, 10);
    NvEvoCaps caps;
    CHECK(nv_evo_read_caps(b.c, b.push, b.notifier(), b.fake.time, caps) == NvEvoStatus::Ok && caps.sor[1].lvds_clk_max == 0x11);
  }
  // The engine never answers: Timeout after 2 s.
  {
    Bench b(0xd9);
    CapsModel model(b, 4, {}, 10);
    model.respond = false;
    NvEvoCaps caps;
    const uint64_t start = b.fake.time.now_us();
    CHECK(nv_evo_read_caps(b.c, b.push, b.notifier(), b.fake.time, caps) == NvEvoStatus::Timeout);
    CHECK(b.fake.time.now_us() - start >= kNvEvoCapsTimeoutUs);
  }
  // Rejected: a notifier view shorter than the class's notifier; NVDisplay and NV04; a push buffer failure.
  {
    Bench b(0xd9);
    NvEvoCaps caps;
    CHECK(nv_evo_read_caps(b.c, b.push, b.notifier().first(0x100), b.fake.time, caps) == NvEvoStatus::BadArgument);
    CHECK(nv_evo_read_caps(chip(0x140), b.push, b.notifier(), b.fake.time, caps) == NvEvoStatus::Unsupported);
    CHECK(nv_evo_read_caps(chip(0x40), b.push, b.notifier(), b.fake.time, caps) == NvEvoStatus::Unsupported);
    CHECK(nv_evo_parse_caps(chip(0x50), ArrayView<const uint32_t>(b.sync.data(), 0x53), caps) == NvEvoStatus::BadArgument);
    CHECK(nv_evo_parse_caps(chip(0x140), ArrayView<const uint32_t>(b.sync.data(), b.sync.size()), caps) == NvEvoStatus::Unsupported);
    std::vector<uint32_t> small(16, 0);
    NvEvoPushBuffer wrong(b.c, b.fake.bar, b.fake.time, b.user, ArrayView<uint32_t>(small.data(), small.size()), NvEvoMemory::SysCoherent);
    CHECK(nv_evo_read_caps(b.c, wrong, b.notifier(), b.fake.time, caps) == NvEvoStatus::BadArgument);
  }
}

void caps_nvd() {
  const NvEvoChip c = chip(0x172);
  FakeNvEvoDisplay fake(c);
  fake.bar.poke(0x640000, 0x0f | 0x0c << 8);   // heads 0 to 3, SORs 2 and 3
  fake.bar.poke(0x640004, 0xffff);
  fake.bar.poke(0x640144 + 2 * 8, 1u << 8 | 1u << 9 | 1u << 11 | 1u << 24 | 1u << 25 | 1u << 26 | 1u << 27 | 0x3);
  fake.bar.poke(0x640608 + 2 * 4, 0x36 | 0x3c << 16 | 0x11u << 24);
  fake.bar.poke(0x640144 + 3 * 8, 1u << 1 | 1u << 3);
  fake.bar.poke(0x6405e8 + 1 * 4, 0x85);
  fake.bar.poke(0x640144 + 1 * 8, 0xffffffffu);   // SOR 1 is absent: its word is not read
  NvEvoCaps caps;
  CHECK(nv_evo_read_caps_nvd(c, fake.bar, caps) == NvEvoStatus::Ok);
  CHECK(caps.head_mask == 0xf && caps.sor_mask == 0xc && caps.window_mask == 0xffff);
  const NvEvoSorCaps& s2 = caps.sor[2];
  CHECK(s2.tmds_a && s2.tmds_b && s2.dual_tmds && s2.dp_a && s2.dp_b && s2.dp_interlace && s2.dp_8lane && s2.lvds18 && s2.lvds24 && !s2.dual_lvds18);
  CHECK(s2.dp_clk_max == 0x36 && s2.tmds_clk_max == 0x3c && s2.lvds_clk_max == 0x11);
  CHECK(caps.sor[3].lvds24 && caps.sor[3].dual_lvds24 && !caps.sor[3].tmds_a && !caps.sor[1].dp_a && caps.head_clk_max[1] == 0x85);
  CHECK(nv_evo_read_caps_nvd(chip(0xd9), fake.bar, caps) == NvEvoStatus::Unsupported);
  fake.bar.set_dead(true);
  CHECK(nv_evo_read_caps_nvd(c, fake.bar, caps) == NvEvoStatus::DeviceLost);
}

}  // namespace

int main() {
  init_methods();
  init_sent();
  caps_evo();
  caps_nvd();
  if (g_failed) {
    printf("NvEvoCoreInitTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("NvEvoCoreInitTest: all passed\n");
  return 0;
}
