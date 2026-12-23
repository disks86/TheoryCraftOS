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

// CDCLK and raw clock (DisplayLegacy.md sections 7.5 and 7.6): every row of the readout tables, the readout through PCI configuration,
// MCHBAR, LCPLL_CTL and the CCK (over the IOSF model), the CDCLK choice for Broadwell, Valleyview and Cherryview with every listed
// user, and the failure cases (missing bus or sideband, a mailbox that fails, a device that reads all-ones).
#include <stdint.h>
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplayLegacyMailboxes.hpp"
#include "FakeIntelDisplayLegacyPci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyClocks.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using intel_display_legacy_test::FakeMailboxes;
using intel_display_legacy_test::FakePci;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

static Chip chip_of(uint16_t id) {
  const Optional<Chip> chip = identify(0x8086, id);
  return chip.has_value() ? *chip : Chip{};
}

static bool cdclk_is(const Chip& chip, const ClockStraps& straps, uint32_t vco, uint32_t expected) {
  const Optional<uint32_t> value = gmch_cdclk(chip, straps, vco);
  if (!value.has_value() || *value != expected) {
    printf("  gmch_cdclk(%s, gcfgc 0x%X, hpllcc %u, vco %u) = %u, expected %u\n", platform_name(chip.platform), straps.gcfgc, straps.hpllcc, vco,
           value.value_or(0), expected);
    return false;
  }
  return true;
}

static ClockStraps gcfgc(uint16_t value) {
  ClockStraps s;
  s.gcfgc = value;
  return s;
}

static void test_fixed_and_strapped() {
  const ClockStraps none;
  CHECK(cdclk_is(chip_of(0x3577), none, 0, 133333));
  CHECK(cdclk_is(chip_of(0x2562), none, 0, 200000));
  CHECK(cdclk_is(chip_of(0x2572), none, 0, 266667));
  CHECK(cdclk_is(chip_of(0x2582), none, 0, 333333));
  CHECK(cdclk_is(chip_of(0x2772), none, 0, 400000));
  CHECK(cdclk_is(chip_of(0x2972), none, 0, 400000));
  CHECK(cdclk_is(chip_of(0x0116), none, 0, 400000));
  CHECK(cdclk_is(chip_of(0x0162), none, 0, 400000));
  CHECK(cdclk_is(chip_of(0x0042), none, 0, 450000));

  // i85x: PCI revision 1 of the host bridge, then HPLLCC.
  const Chip i85x = chip_of(0x3582);
  ClockStraps s;
  s.host_bridge_revision = 1;
  s.hpllcc = 7;
  CHECK(cdclk_is(i85x, s, 0, 133333));
  s.host_bridge_revision = 2;
  const uint32_t hpllcc[8] = {200000, 200000, 133333, 266667, 200000, 266667, 266667, 250000};
  for (uint8_t i = 0; i < 8; ++i) {
    s.hpllcc = static_cast<uint8_t>(0xF8 | i);   // only bits 2:0 count
    CHECK(cdclk_is(i85x, s, 0, hpllcc[i]));
  }
  // i915GM and i945GM.
  CHECK(cdclk_is(chip_of(0x2592), gcfgc(0x80 | 0x40), 0, 133333));
  CHECK(cdclk_is(chip_of(0x2592), gcfgc(0x40), 0, 333333));
  CHECK(cdclk_is(chip_of(0x2592), gcfgc(0x30), 0, 190000));
  CHECK(cdclk_is(chip_of(0x27A2), gcfgc(0x80), 0, 133333));
  CHECK(cdclk_is(chip_of(0x27A2), gcfgc(0x40), 0, 320000));
  CHECK(cdclk_is(chip_of(0x27AE), gcfgc(0x00), 0, 200000));
  // Pineview.
  const Chip pnv = chip_of(0xA011);
  const uint32_t pineview[8] = {266667, 333333, 444444, 0, 0, 200000, 133333, 166667};
  for (uint16_t i = 0; i < 8; ++i) {
    if (pineview[i]) CHECK(cdclk_is(pnv, gcfgc(static_cast<uint16_t>(i << 4)), 0, pineview[i]));
    else CHECK(!gmch_cdclk(pnv, gcfgc(static_cast<uint16_t>(i << 4)), 0).has_value());
  }
  // G33/G45 divisor table.
  const Chip g33 = chip_of(0x29C2), g45 = chip_of(0x2E22);
  CHECK(cdclk_is(g33, gcfgc(0x00), 3200000, 266667));
  CHECK(cdclk_is(g33, gcfgc(0x50), 3200000, 200000));
  CHECK(cdclk_is(g33, gcfgc(0x30), 4000000, 500000));
  CHECK(cdclk_is(g45, gcfgc(0x40), 4800000, 600000));
  CHECK(cdclk_is(g45, gcfgc(0x20), 5333333, 444444));
  CHECK(cdclk_is(g45, gcfgc(0x50), 5333333, 190476));
  CHECK(cdclk_is(g45, gcfgc(0x60), 3200000, 190476));   // index outside the table
  CHECK(cdclk_is(g33, gcfgc(0x00), 6400000, 190476));   // VCO outside the table
  // i965GM: bits 12:8 minus 1.
  const Chip i965gm = chip_of(0x2A02);
  CHECK(cdclk_is(i965gm, gcfgc(0x0100), 4000000, 200000));
  CHECK(cdclk_is(i965gm, gcfgc(0x0200), 3200000, 320000));
  CHECK(cdclk_is(i965gm, gcfgc(0x0300), 5333333, 380952));
  CHECK(!gmch_cdclk(i965gm, gcfgc(0x0000), 4000000).has_value());
  CHECK(!gmch_cdclk(i965gm, gcfgc(0x0400), 4000000).has_value());
  CHECK(!gmch_cdclk(i965gm, gcfgc(0x0100), 6400000).has_value());
  // GM45.
  const Chip gm45 = chip_of(0x2A42);
  CHECK(cdclk_is(gm45, gcfgc(0x1000), 2666667, 333333));
  CHECK(cdclk_is(gm45, gcfgc(0x0000), 5333333, 222222));
  CHECK(cdclk_is(gm45, gcfgc(0x1000), 3200000, 320000));
  CHECK(cdclk_is(gm45, gcfgc(0x0000), 3200000, 228571));
  CHECK(!gmch_cdclk(gm45, gcfgc(0x1000), 6400000).has_value());
  // Platforms read elsewhere.
  CHECK(!gmch_cdclk(chip_of(0x0412), none, 0).has_value() && !gmch_cdclk(chip_of(0x0F31), none, 0).has_value());

  // HPLL VCO rows.
  CHECK(*hpll_vco_from_index(g33, 4) == 6400000 && *hpll_vco_from_index(pnv, 4) == 2666667 && *hpll_vco_from_index(i965gm, 6) == 4266667);
  CHECK(*hpll_vco_from_index(g45, 3) == 4800000 && !hpll_vco_from_index(g45, 4).has_value() && *hpll_vco_from_index(gm45, 5) == 4266667);
  CHECK(!hpll_vco_from_index(gm45, 6).has_value() && !hpll_vco_from_index(chip_of(0x2772), 0).has_value());
}

static void test_lcpll_and_cck() {
  const Chip hsw = chip_of(0x0412), hsw_ult = chip_of(0x0A16), bdw = chip_of(0x1612);
  CHECK(*lcpll_cdclk(hsw, 1u << 21, false) == 800000);
  CHECK(*lcpll_cdclk(hsw, 1u << 26, true) == 450000);
  CHECK(*lcpll_cdclk(hsw, 0, false) == 450000);
  CHECK(*lcpll_cdclk(hsw, 1u << 26, false) == 540000);
  CHECK(*lcpll_cdclk(hsw_ult, 1u << 26, false) == 337500);
  const uint32_t bdw_values[4] = {450000, 540000, 337500, 675000};
  for (uint32_t f = 0; f < 4; ++f) CHECK(*lcpll_cdclk(bdw, f << 26, false) == bdw_values[f]);
  CHECK(*lcpll_cdclk(bdw, 3u << 26 | 1u << 21, false) == 800000);
  CHECK(!lcpll_cdclk(chip_of(0x0162), 0, false).has_value());

  CHECK(cck_hpll_vco(0) == 800000 && cck_hpll_vco(1) == 1600000 && cck_hpll_vco(2) == 2000000 && cck_hpll_vco(0xFF) == 2400000);
  CHECK(cck_clock(1600000, 7u << 8) == 400000);
  CHECK(cck_clock(1600000, 11u << 8 | 3) == 266667);   // the divider field (4:0) does not count, the status does
  CHECK(cck_clock(2000000, 11u << 8) == 333333);
  CHECK(cck_clock(1600000, 15u << 8) == 200000);
}

static void test_read_cdclk() {
  FakeDriverTime time;
  {  // Valleyview through the CCK.
    RegisterModel mmio("mmio", 0x200000);
    FakeMailboxes boxes(mmio);
    Sideband sideband(mmio, time);
    boxes.set_iosf(0x14, 0x08, 1);
    boxes.set_iosf(0x14, 0x6B, 11u << 8 | 11);
    const Optional<CdclkState> state = read_cdclk(chip_of(0x0F31), mmio, nullptr, &sideband, Fuses{});
    CHECK(state.has_value() && state->cdclk == 266667 && state->vco == 1600000);
    CHECK(!read_cdclk(chip_of(0x0F31), mmio, nullptr, nullptr, Fuses{}).has_value());
    boxes.iosf_never_completes(true);
    CHECK(!read_cdclk(chip_of(0x22B0), mmio, nullptr, &sideband, Fuses{}).has_value());
  }
  {  // Haswell from LCPLL_CTL, the fuse, and a dead device.
    RegisterModel mmio("mmio", 0x200000);
    mmio.poke(0x130040, 1u << 30 | 1u << 26);
    Fuses fuses;
    CHECK(read_cdclk(chip_of(0x0412), mmio, nullptr, nullptr, fuses)->cdclk == 540000);
    fuses.cdclk_limited = true;
    CHECK(read_cdclk(chip_of(0x0412), mmio, nullptr, nullptr, fuses)->cdclk == 450000);
    mmio.set_dead(true);
    CHECK(!read_cdclk(chip_of(0x0412), mmio, nullptr, nullptr, fuses).has_value());
  }
  {  // G45: GCFGC from 0:2.0 and HPLLVCO from the MCHBAR mirror.
    RegisterModel mmio("mmio", 0x200000);
    mmio.poke(0x10C38, 0xFFFFFFF8u | 2);   // index 2: 5333333
    FakePci bus;
    bus.add(0, 2, 0, 0x8086, 0x2E22, 0x03, 0x00);
    bus.set_config(0, 2, 0, 0xF0, 0xFFFF0020);   // only the low word is GCFGC: index 2
    const Optional<CdclkState> state = read_cdclk(chip_of(0x2E22), mmio, &bus, nullptr, Fuses{});
    CHECK(state.has_value() && state->cdclk == 444444 && state->vco == 5333333);
    CHECK(!read_cdclk(chip_of(0x2E22), mmio, nullptr, nullptr, Fuses{}).has_value());
    CHECK(bus.writes.empty() && mmio.write_count() == 0);
  }
  {  // GM45 reads the byte register HPLLVCO_MOBILE.
    RegisterModel mmio("mmio", 0x200000);
    mmio.define(0x10C0F).width(1).reset_value(4);   // 2666667
    FakePci bus;
    bus.add(0, 2, 0, 0x8086, 0x2A42, 0x03, 0x00);
    bus.set_config(0, 2, 0, 0xF0, 0x1000);
    const Optional<CdclkState> state = read_cdclk(chip_of(0x2A42), mmio, &bus, nullptr, Fuses{});
    CHECK(state.has_value() && state->cdclk == 333333 && state->vco == 2666667);
    CHECK(mmio.violations().empty());
    CHECK(mmio.read_count(0x10C38) == 0);
  }
  {  // i85x: revision of 0:0.0 and HPLLCC of 0:0.3.
    RegisterModel mmio("mmio", 0x200000);
    FakePci bus;
    bus.add(0, 0, 0, 0x8086, 0x3580, 0x06, 0x00);
    bus.add(0, 0, 3, 0x8086, 0x3584, 0x08, 0x80);
    bus.set_config(0, 0, 0, 0x08, 0x06000002);
    bus.set_config(0, 0, 3, 0xC0, 0x00000007);
    CHECK(read_cdclk(chip_of(0x3582), mmio, &bus, nullptr, Fuses{})->cdclk == 250000);
    bus.set_config(0, 0, 0, 0x08, 0x06000001);
    CHECK(read_cdclk(chip_of(0x3582), mmio, &bus, nullptr, Fuses{})->cdclk == 133333);
  }
  {  // Fixed platforms need nothing.
    RegisterModel mmio("mmio", 0x200000);
    CHECK(read_cdclk(chip_of(0x0162), mmio, nullptr, nullptr, Fuses{})->cdclk == 400000);
    CHECK(mmio.accesses().empty());
  }
}

static void test_choice() {
  const Chip bdw = chip_of(0x1612), bdw_ult = chip_of(0x1616), bdw_ulx = chip_of(0x161E);
  Fuses fuses;
  CHECK(max_cdclk(bdw, fuses, 0) == 675000 && max_cdclk(bdw_ult, fuses, 0) == 540000 && max_cdclk(bdw_ulx, fuses, 0) == 450000);
  fuses.cdclk_limited = true;
  CHECK(max_cdclk(bdw, fuses, 0) == 450000);
  CHECK(max_cdclk(chip_of(0x0F31), Fuses{}, 0) == 400000 && max_cdclk(chip_of(0x22B0), Fuses{}, 0) == 320000);
  CHECK(max_cdclk(chip_of(0x0412), Fuses{}, 540000) == 540000);
  CHECK(cdclk_guardband(Platform::Haswell) == 100 && cdclk_guardband(Platform::Cherryview) == 95 && cdclk_guardband(Platform::Valleyview) == 90);

  const PlaneDemand primary4{PlaneKind::Primary, 4, true, 0, 0};
  const PlaneDemand primary8{PlaneKind::Primary, 8, true, 0, 0};
  {  // Broadwell 3840x2160@60 (533250 kHz).
    PipeDemand pipe;
    pipe.pixel_rate_khz = 533250;
    pipe.planes = ArrayView<const PlaneDemand>(&primary4, 1);
    const Optional<CdclkChoice> choice = choose_cdclk(Platform::Broadwell, ArrayView<const PipeDemand>(&pipe, 1), 0, 675000);
    CHECK(choice.has_value() && choice->cdclk == 540000 && choice->voltage_level == 1);
    pipe.ips = true;   // 95%: 561316
    CHECK(pipe_min_cdclk(Platform::Broadwell, pipe) == 561316);
    const Optional<CdclkChoice> with_ips = choose_cdclk(Platform::Broadwell, ArrayView<const PipeDemand>(&pipe, 1), 0, 675000);
    CHECK(with_ips.has_value() && with_ips->cdclk == 675000 && with_ips->voltage_level == 3);
    CHECK(!choose_cdclk(Platform::Broadwell, ArrayView<const PipeDemand>(&pipe, 1), 0, 540000).has_value());
  }
  {  // Broadwell steps and levels; audio on HBR2 x4 needs 432000.
    PipeDemand pipe;
    pipe.pixel_rate_khz = 100000;
    CHECK(choose_cdclk(Platform::Broadwell, ArrayView<const PipeDemand>(&pipe, 1), 0, 675000)->cdclk == 337500);
    CHECK(choose_cdclk(Platform::Broadwell, ArrayView<const PipeDemand>(&pipe, 1), 0, 675000)->voltage_level == 2);
    pipe.dp_audio = true;
    pipe.dp_link_rate_khz = 540000;
    pipe.dp_lanes = 4;
    const Optional<CdclkChoice> audio = choose_cdclk(Platform::Broadwell, ArrayView<const PipeDemand>(&pipe, 1), 0, 675000);
    CHECK(audio->cdclk == 450000 && audio->voltage_level == 0);
    pipe.dp_lanes = 2;
    CHECK(choose_cdclk(Platform::Broadwell, ArrayView<const PipeDemand>(&pipe, 1), 0, 675000)->cdclk == 337500);
    PipeDemand big;
    big.pixel_rate_khz = 460000;
    const PipeDemand two[2] = {pipe, big};
    CHECK(choose_cdclk(Platform::Broadwell, ArrayView<const PipeDemand>(two), 0, 675000)->cdclk == 540000);
  }
  {  // Valleyview: 90% guardband, freq_320 by the VCO, 400000 above it, DSI and audio minima, 200000 with no pipe.
    PipeDemand pipe;
    pipe.pixel_rate_khz = 148500;
    pipe.planes = ArrayView<const PlaneDemand>(&primary4, 1);
    CHECK(pipe_min_cdclk(Platform::Valleyview, pipe) == 165000);
    Optional<CdclkChoice> c = choose_cdclk(Platform::Valleyview, ArrayView<const PipeDemand>(&pipe, 1), 1600000, 400000);
    CHECK(c->cdclk == 266667 && c->voltage_level == 1);
    pipe.dsi = true;
    c = choose_cdclk(Platform::Valleyview, ArrayView<const PipeDemand>(&pipe, 1), 1600000, 400000);
    CHECK(c->cdclk == 320000 && c->voltage_level == 2);
    c = choose_cdclk(Platform::Valleyview, ArrayView<const PipeDemand>(&pipe, 1), 2000000, 400000);
    CHECK(c->cdclk == 333333 && c->voltage_level == 2);
    pipe.dsi = false;
    pipe.dp_audio = true;
    pipe.dp_link_rate_khz = 270000;
    CHECK(choose_cdclk(Platform::Valleyview, ArrayView<const PipeDemand>(&pipe, 1), 1600000, 400000)->cdclk == 320000);
    pipe.dp_audio = false;
    pipe.pixel_rate_khz = 300000;
    c = choose_cdclk(Platform::Valleyview, ArrayView<const PipeDemand>(&pipe, 1), 1600000, 400000);
    CHECK(c->cdclk == 400000 && c->voltage_level == 2);
    CHECK(!choose_cdclk(Platform::Valleyview, ArrayView<const PipeDemand>(&pipe, 1), 0, 400000).has_value());
    c = choose_cdclk(Platform::Valleyview, ArrayView<const PipeDemand>(), 1600000, 400000);
    CHECK(c->cdclk == 200000 && c->voltage_level == 0);
  }
  {  // Cherryview: 95% guardband, no 400000, level from the divider.
    PipeDemand pipe;
    pipe.pixel_rate_khz = 148500;
    CHECK(pipe_min_cdclk(Platform::Cherryview, pipe) == 156316);
    Optional<CdclkChoice> c = choose_cdclk(Platform::Cherryview, ArrayView<const PipeDemand>(&pipe, 1), 1600000, 320000);
    CHECK(c->cdclk == 266667 && c->voltage_level == 11);
    pipe.pixel_rate_khz = 280000;
    c = choose_cdclk(Platform::Cherryview, ArrayView<const PipeDemand>(&pipe, 1), 1600000, 320000);
    CHECK(c->cdclk == 320000 && c->voltage_level == 9);
    pipe.pixel_rate_khz = 310000;
    CHECK(!choose_cdclk(Platform::Cherryview, ArrayView<const PipeDemand>(&pipe, 1), 1600000, 320000).has_value());
    pipe.dsi = true;   // no DSI minimum on Cherryview
    pipe.pixel_rate_khz = 100000;
    CHECK(choose_cdclk(Platform::Cherryview, ArrayView<const PipeDemand>(&pipe, 1), 1600000, 320000)->cdclk == 266667);
  }
  CHECK(!choose_cdclk(Platform::Haswell, ArrayView<const PipeDemand>(), 0, 540000).has_value());

  // Plane ratios.
  CHECK(plane_min_cdclk(Platform::G45, 100000, primary8, 1, false) == 125000);
  CHECK(plane_min_cdclk(Platform::I945G, 100000, primary8, 1, true) == 62500);
  CHECK(plane_min_cdclk(Platform::SandyBridge, 100000, primary4, 1, false) == 100000);
  CHECK(plane_min_cdclk(Platform::IvyBridge, 100000, primary4, 2, false) == 106250);
  CHECK(plane_min_cdclk(Platform::IvyBridge, 100000, primary8, 2, false) == 125000);
  CHECK(plane_min_cdclk(Platform::IvyBridge, 100000, primary8, 1, false) == 112500);
  const PlaneDemand ivb_scaled{PlaneKind::Sprite, 4, true, 1920, 1280};
  CHECK(plane_min_cdclk(Platform::IvyBridge, 100000, ivb_scaled, 2, false) == 178125);
  const PlaneDemand ivb_scaled2{PlaneKind::Sprite, 2, false, 1280, 1920};   // upscaled: x 1280/1280
  CHECK(plane_min_cdclk(Platform::IvyBridge, 100000, ivb_scaled2, 2, false) == 103125);
  CHECK(plane_min_cdclk(Platform::Broadwell, 100000, primary8, 2, false) == 125000);
  CHECK(plane_min_cdclk(Platform::Haswell, 100000, primary8, 1, false) == 112500);
  CHECK(plane_min_cdclk(Platform::Haswell, 100000, primary4, 2, false) == 100000);
  CHECK(plane_min_cdclk(Platform::Valleyview, 100000, primary4, 3, false) == 112500);
  CHECK(plane_min_cdclk(Platform::Cherryview, 100000, primary8, 3, false) == 137500);
  CHECK(plane_min_cdclk(Platform::Valleyview, 100000, primary4, 2, false) == 106250);
  CHECK(plane_min_cdclk(Platform::Valleyview, 100000, primary4, 1, false) == 100000);
  CHECK(plane_min_cdclk(Platform::Valleyview, 100000, primary8, 1, false) == 125000);
  const PlaneDemand g4x_sprite{PlaneKind::Sprite, 4, true, 1920, 960};
  CHECK(plane_min_cdclk(Platform::G45, 100000, g4x_sprite, 2, false) == 142858);
  const PlaneDemand g4x_yuv{PlaneKind::Sprite, 2, false, 1920, 960};
  CHECK(plane_min_cdclk(Platform::SandyBridge, 100000, g4x_yuv, 2, false) == 125000);
  const PlaneDemand g4x_unscaled{PlaneKind::Sprite, 4, true, 0, 0};
  CHECK(plane_min_cdclk(Platform::Ironlake, 90000, g4x_unscaled, 2, false) == 112500);
  const PlaneDemand g4x_extreme{PlaneKind::Sprite, 4, true, 4096, 8};   // decimate 9: no limit left
  CHECK(plane_min_cdclk(Platform::G45, 100000, g4x_extreme, 2, false) == 0xFFFFFFFFu);
  const PlaneDemand gen3_sprite{PlaneKind::Sprite, 4, true, 0, 0};
  CHECK(plane_min_cdclk(Platform::I945G, 100000, gen3_sprite, 2, false) == 0);
}

static void test_raw_clock() {
  const Chip g45 = chip_of(0x2E22), gm45 = chip_of(0x2A42), pnv = chip_of(0xA001);
  CHECK(*fsb_from_clkcfg(gm45, 0) == 400000 && *fsb_from_clkcfg(gm45, 1) == 533333 && *fsb_from_clkcfg(gm45, 3) == 666667);
  CHECK(*fsb_from_clkcfg(gm45, 2) == 800000 && *fsb_from_clkcfg(gm45, 6) == 1066667 && *fsb_from_clkcfg(gm45, 7) == 1333333);
  CHECK(!fsb_from_clkcfg(gm45, 4).has_value() && !fsb_from_clkcfg(pnv, 5).has_value() && *fsb_from_clkcfg(pnv, 0) == 400000);
  CHECK(*fsb_from_clkcfg(g45, 5) == 400000 && *fsb_from_clkcfg(g45, 0) == 1066667 && *fsb_from_clkcfg(g45, 4) == 1333333);
  CHECK(*fsb_from_clkcfg(g45, 6) == 1600000 && *fsb_from_clkcfg(g45, 0xFA) == 800000 && !fsb_from_clkcfg(g45, 7).has_value());
  CHECK(*ironlake_fsb_from_csipll0(0x0C) == 3200000 && *ironlake_fsb_from_csipll0(0xC18) == 6400000);
  CHECK(*ironlake_fsb_from_csipll0(0x0E) == 3733333 && *ironlake_fsb_from_csipll0(0x16) == 5866667);
  CHECK(!ironlake_fsb_from_csipll0(0x0D).has_value());

  FakeDriverTime time;
  {
    RegisterModel mmio("mmio", 0x200000);
    mmio.poke(0xC6204, 0x0000307D);   // 125 MHz plus other fields
    CHECK(*read_raw_clock(chip_of(0x0126), mmio, nullptr) == 125000);
    mmio.poke(0xC6204, 0);
    CHECK(!read_raw_clock(chip_of(0x0126), mmio, nullptr).has_value());
    mmio.set_dead(true);
    CHECK(!read_raw_clock(chip_of(0x0A16), mmio, nullptr).has_value());
  }
  {
    RegisterModel mmio("mmio", 0x200000);
    FakeMailboxes boxes(mmio);
    Sideband sideband(mmio, time);
    boxes.set_iosf(0x14, 0x08, 1);
    boxes.set_iosf(0x14, 0x6C, 15u << 8);
    CHECK(*read_raw_clock(chip_of(0x22B0), mmio, &sideband) == 200000);
    CHECK(mmio.writes_to(0x186024) == std::vector<uint64_t>{200});
    CHECK(!read_raw_clock(chip_of(0x22B0), mmio, nullptr).has_value());
  }
  {
    RegisterModel mmio("mmio", 0x200000);
    mmio.poke(0x10C00, 0x32);   // memory 667 (bits 6:4), FSB code 2: 800 MHz
    CHECK(*read_raw_clock(g45, mmio, nullptr) == 200000);
    mmio.poke(0x10C00, 0x01);
    CHECK(*read_raw_clock(pnv, mmio, nullptr) == 133333);
    mmio.poke(0x10C00, 0x04);
    CHECK(!read_raw_clock(gm45, mmio, nullptr).has_value());
    CHECK(!read_raw_clock(chip_of(0x2772), mmio, nullptr).has_value());
  }
}

int main() {
  test_fixed_and_strapped();
  test_lcpll_and_cck();
  test_read_cdclk();
  test_choice();
  test_raw_clock();
  if (g_failed) {
    printf("IntelDisplayLegacyClocksTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyClocksTest: all passed\n");
  return 0;
}
