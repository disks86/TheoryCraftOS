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

// Stolen memory and GTT size of the Intel memory-and-submission unit (MemoryAndSubmission.md 4.2, 8, 9.1), against register models
// written from the document.
#include <stdio.h>
#include "FakeIntelMemRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStolen.hpp"

using namespace hardware::intel_mem;
using drivertest::IntelMemRig;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MiB = 1024 * 1024, KiB = 1024, GiB = 1024 * MiB;

uint64_t stolen(Platform p, uint32_t control) {
  uint64_t bytes = 0;
  if (decode_stolen_size(make_device(p), control, &bytes) != MemStatus::Ok) return ~uint64_t{0};
  return bytes;
}
uint64_t gtt(Platform p, uint32_t control, uint32_t pgtbl = 0, uint64_t aperture = 0) {
  uint64_t bytes = 0;
  if (decode_gtt_size(make_device(p), control, pgtbl, aperture, &bytes) != MemStatus::Ok) return ~uint64_t{0};
  return bytes;
}
constexpr uint64_t kBad = ~uint64_t{0};

void test_stolen_size_rows() {
  // i830, i845G: bits 6:4.
  CHECK(stolen(Platform::I830, 0x10) == 0);
  CHECK(stolen(Platform::I830, 0x20) == 512 * KiB);
  CHECK(stolen(Platform::I845G, 0x30) == MiB);
  CHECK(stolen(Platform::I845G, 0x40) == 8 * MiB);
  CHECK(stolen(Platform::I830, 0x50) == kBad);
  // i85x to 945: bits 7:4, 1 to 7.
  const uint64_t small[] = {0, 1, 4, 8, 16, 32, 48, 64};
  for (uint32_t c = 0; c < 8; ++c) {
    CHECK(stolen(Platform::I85x, c << 4) == small[c] * MiB);
    CHECK(stolen(Platform::I945GM, c << 4) == small[c] * MiB);
  }
  CHECK(stolen(Platform::I915G, 0x80) == kBad);
  // G33 to Ironlake add 8 to 0xd.
  const uint64_t big[] = {128, 256, 96, 160, 224, 352};
  for (uint32_t c = 8; c <= 0xd; ++c) {
    CHECK(stolen(Platform::G33, c << 4) == big[c - 8] * MiB);
    CHECK(stolen(Platform::Ironlake, c << 4) == big[c - 8] * MiB);
    CHECK(stolen(Platform::I965GM, c << 4) == big[c - 8] * MiB);
  }
  CHECK(stolen(Platform::G4x, 0xe0) == kBad);
  // Gen 6/7: bits 7:3 x 32 MiB.
  CHECK(stolen(Platform::SandyBridge, 5u << 3) == 160 * MiB);
  CHECK(stolen(Platform::Haswell, 0x1fu << 3) == 31 * 32 * MiB);
  CHECK(stolen(Platform::Valleyview, 2u << 3) == 64 * MiB);
  // Broadwell: bits 15:8 x 32 MiB (no 0xf0 rule).
  CHECK(stolen(Platform::Broadwell, 0xf1u << 8) == 0xf1 * 32 * MiB);
  // Cherryview: three ranges.
  CHECK(stolen(Platform::Cherryview, 0x10u << 3) == 16 * 32 * MiB);
  CHECK(stolen(Platform::Cherryview, 0x11u << 3) == 8 * MiB);
  CHECK(stolen(Platform::Cherryview, 0x16u << 3) == 28 * MiB);
  CHECK(stolen(Platform::Cherryview, 0x17u << 3) == 36 * MiB);
  CHECK(stolen(Platform::Cherryview, 0x1fu << 3) == 68 * MiB);
  // Gen 9+: below 0xf0 x 32 MiB, from 0xf0 4 MiB steps from 4 MiB.
  CHECK(stolen(Platform::Skylake, 0x2u << 8) == 64 * MiB);
  CHECK(stolen(Platform::TigerLake, 0xf0u << 8) == 4 * MiB);
  CHECK(stolen(Platform::IceLake, 0xf3u << 8) == 16 * MiB);
  // Meteor Lake GGC.
  CHECK(stolen(Platform::MeteorLake, 0x4u << 8) == 128 * MiB);
  CHECK(stolen(Platform::MeteorLake, 0xf0u << 8) == 4 * MiB);
  CHECK(stolen(Platform::LunarLake, 0xfeu << 8) == 60 * MiB);
  CHECK(stolen(Platform::MeteorLake, 0x5u << 8) == kBad);
  CHECK(stolen(Platform::MeteorLake, 0xffu << 8) == kBad);
  // Discrete 12.50+: no GMS field.
  CHECK(stolen(Platform::Dg2, 0) == kBad);
}

void test_gtt_size_rows() {
  CHECK(gtt(Platform::I830, 1) == 64 * MiB / 4096 * 4);
  CHECK(gtt(Platform::I845G, 0) == 128 * MiB / 4096 * 4);
  CHECK(gtt(Platform::I865G, 0, 0, 128 * MiB) == 128 * KiB);
  CHECK(gtt(Platform::I945G, 0, 0, 256 * MiB) == 256 * KiB);
  CHECK(gtt(Platform::I915GM, 0, 0, 0) == kBad);
  CHECK(gtt(Platform::G33, 1u << 8) == MiB);
  CHECK(gtt(Platform::Pineview, 2u << 8) == 2 * MiB);
  CHECK(gtt(Platform::G33, 3u << 8) == kBad);
  // 965: PGTBL_CTL bits 3:1.
  const uint64_t sizes965[] = {512 * KiB, 256 * KiB, 128 * KiB, MiB, 2 * MiB, 1536 * KiB};
  for (uint32_t c = 0; c < 6; ++c) CHECK(gtt(Platform::I965G, 0, c << 1) == sizes965[c]);
  CHECK(gtt(Platform::I965GM, 0, 6u << 1) == kBad);
  // G4x / Ironlake bits 11:8.
  CHECK(gtt(Platform::G4x, 1u << 8) == MiB);
  CHECK(gtt(Platform::G4x, 3u << 8) == 2 * MiB);
  CHECK(gtt(Platform::Ironlake, 9u << 8) == MiB);
  CHECK(gtt(Platform::Ironlake, 0xau << 8) == 1536 * KiB);
  CHECK(gtt(Platform::Ironlake, 0xbu << 8) == 2 * MiB);
  CHECK(gtt(Platform::Ironlake, 2u << 8) == kBad);
  // Gen 6/7: bits 9:8 in MiB.
  CHECK(gtt(Platform::SandyBridge, 2u << 8) == 2 * MiB);
  CHECK(gtt(Platform::IvyBridge, 0) == kBad);
  // Gen 8+: bits 7:6.
  CHECK(gtt(Platform::Broadwell, 0) == 0);
  CHECK(gtt(Platform::Broadwell, 3u << 6) == 8 * MiB);
  CHECK(gtt(Platform::Skylake, 1u << 6) == 2 * MiB);
  CHECK(gtt(Platform::Cherryview, 1u << 8) == 2 * MiB);
  CHECK(gtt(Platform::MeteorLake, 3u << 6) == 8 * MiB);
  CHECK(gtt(Platform::MeteorLake, 2u << 6) == kBad);
  CHECK(gtt(Platform::Dg2, 0) == 8 * MiB);
  CHECK(gtt(Platform::Battlemage, 0) == 8 * MiB);
  // Entries and address space.
  CHECK(ggtt_entries(make_device(Platform::SandyBridge), 2 * MiB) == 512 * 1024);
  CHECK(ggtt_address_space(make_device(Platform::SandyBridge), 2 * MiB) == 2 * GiB);
  CHECK(ggtt_address_space(make_device(Platform::Skylake), 8 * MiB) == 4 * GiB);
  CHECK(ggtt_address_space(make_device(Platform::I945G), 256 * KiB) == 256 * MiB);
  // Sources of the control word.
  CHECK(gmch_source(make_device(Platform::Ironlake)) == GmchSource::Bridge);
  CHECK(gmch_source(make_device(Platform::Dg1)) == GmchSource::Device);
  CHECK(gmch_source(make_device(Platform::Dg2)) == GmchSource::Fixed);
  CHECK(gmch_source(make_device(Platform::MeteorLake)) == GmchSource::Ggc);
  CHECK(gmch_source(make_device(Platform::Battlemage)) == GmchSource::Fixed);
  // WOPCM codes.
  uint64_t w = 0;
  const uint64_t wopcm[] = {1, 2, 4, 8, 0, 16, 32, 0};
  for (uint32_t c = 0; c < 8; ++c) {
    const MemStatus st = decode_wopcm_size(uint64_t{c} << 7, &w);
    CHECK((wopcm[c] == 0) == (st == MemStatus::Invalid));
    CHECK(w == wopcm[c] * MiB);
  }
  uint32_t code = 0;
  CHECK(pgtbl_size_code(1536 * KiB, &code) && code == 5);
  CHECK(!pgtbl_size_code(3 * MiB, &code));
  CHECK(pgtbl_gtt_address(make_device(Platform::I965G), 0x3ff00031) == 0x33ff00000ull);
  CHECK(pgtbl_gtt_address(make_device(Platform::I945G), 0x3ff00031) == 0x3ff00000ull);
}

void test_gen2_probes() {
  // i830: top = DRB3 x 32 MiB, TSEG 1 MiB (ESMRAMC 0x91 bits 1:0 = 3), stolen 8 MiB (code 4).
  {
    IntelMemRig rig(Platform::I830);
    RegisterModel bridge("bridge", 256);
    bridge.define(0x52).width(2).reset_value(0x41);   // 64 MiB aperture, 8 MiB stolen
    bridge.define(0x63).width(1).reset_value(8);      // 256 MiB
    bridge.define(0x91).width(1).reset_value(3);
    rig.gt.regs.poke(0x2020, 0x00000001);             // the GTT outside stolen memory
    StolenSources s;
    s.bridge = &bridge;
    StolenLayout out;
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Ok);
    CHECK(out.stolen_bytes == 8 * MiB);
    CHECK(out.stolen_base == 256 * MiB - MiB - 8 * MiB);
    CHECK(out.gtt_bytes == 64 * MiB / 4096 * 4);
    CHECK(out.stolen_usable);
    CHECK(out.reserved_bytes == 0);
    // TSEG enabled with bit 1 clear: 512 KiB.
    bridge.poke(0x91, 1);
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Ok);
    CHECK(out.stolen_base == 256 * MiB - 512 * KiB - 8 * MiB);
    // A dead bridge.
    bridge.set_dead(true);
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Dead);
    // No bridge given.
    CHECK(probe_stolen(rig.device, rig.uncore, StolenSources{}, &out) == MemStatus::BadArgument);
  }
  // i85x: DRB3 in function 1 at 0x43; TSEG 1 MiB from 0x61 bit 0. The GTT sits at the start of stolen memory and is taken out.
  {
    IntelMemRig rig(Platform::I85x);
    RegisterModel bridge("bridge", 256), fn1("fn1", 256);
    bridge.define(0x52).width(2).reset_value(0x40);   // 16 MiB
    bridge.define(0x61).width(1).reset_value(1);
    fn1.define(0x43).width(1).reset_value(16);        // 512 MiB
    const uint64_t base = 512 * MiB - MiB - 16 * MiB;
    rig.gt.regs.poke(0x2020, static_cast<uint32_t>(base) | 1);
    StolenSources s;
    s.bridge = &bridge;
    s.bridge_function1 = &fn1;
    s.aperture_bytes = 128 * MiB;
    StolenLayout out;
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Ok);
    CHECK(out.gtt_bytes == 128 * KiB);
    CHECK(out.gtt_in_stolen_base == base && out.gtt_in_stolen_bytes == 128 * KiB);
    CHECK(out.stolen_base == base + 128 * KiB);
    CHECK(out.stolen_bytes == 16 * MiB - 128 * KiB);
    s.bridge_function1 = nullptr;
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::BadArgument);
  }
  // i865: TOUD x 64 KiB + TSEG.
  {
    IntelMemRig rig(Platform::I865G);
    RegisterModel bridge("bridge", 256);
    bridge.define(0x52).width(2).reset_value(0x30);   // 8 MiB
    bridge.define(0xc4).width(2).reset_value(0x1000); // 256 MiB
    bridge.define(0x9e).width(1).reset_value(7);      // TSEG 1 MiB
    StolenSources s;
    s.bridge = &bridge;
    s.aperture_bytes = 64 * MiB;
    StolenLayout out;
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Ok);
    CHECK(out.stolen_base == 256 * MiB + MiB);
    CHECK(out.stolen_bytes == 8 * MiB);
  }
}

void test_gen3_to_5() {
  // 945: BSM; a GTT at the end of stolen memory.
  {
    IntelMemRig rig(Platform::I945GM);
    RegisterModel bridge("bridge", 256), dev("dev", 256);
    bridge.define(0x52).width(2).reset_value(0x50);   // 32 MiB
    dev.define(0x5c).reset_value(0x7e000000);
    rig.gt.regs.poke(0x2020, 0x7e000000 + 32 * MiB - 256 * KiB + 1);
    StolenSources s;
    s.bridge = &bridge;
    s.device = &dev;
    s.aperture_bytes = 256 * MiB;
    StolenLayout out;
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Ok);
    CHECK(out.stolen_base == 0x7e000000 && out.stolen_bytes == 32 * MiB - 256 * KiB);
    CHECK(out.ggtt_bytes == 256 * MiB);
    // VT-d does not matter before... it does: gen 3 with VT-d is unusable.
    IntelMemDevice d = rig.device;
    d.vtd_active = true;
    CHECK(probe_stolen(d, rig.uncore, s, &out) == MemStatus::Ok && !out.stolen_usable);
    s.virtualized = true;
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Ok && !out.stolen_usable);
    dev.set_dead(true);
    s.virtualized = false;
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Dead);
  }
  // 965: PGTBL_CTL gives the size; the GTT address has bits 35:32 in 7:4.
  {
    IntelMemRig rig(Platform::I965G);
    RegisterModel bridge("bridge", 256), dev("dev", 256);
    bridge.define(0x52).width(2).reset_value(0x80);   // 128 MiB
    dev.define(0x5c).reset_value(0x70000000);
    rig.gt.regs.poke(0x2020, (4u << 1) | 1);          // 2 MiB, at address 0 (outside stolen)
    StolenSources s;
    s.bridge = &bridge;
    s.device = &dev;
    StolenLayout out;
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Ok);
    CHECK(out.gtt_bytes == 2 * MiB && out.ggtt_entries == 512 * 1024);
    CHECK(out.stolen_bytes == 128 * MiB);
    CHECK(rig.gt.regs.writes_to(0x2020).empty());   // 965 does not rewrite PGTBL_CTL
  }
  // G4x (GM45): PGTBL_CTL2 bit 0 cleared, PGTBL_CTL bits 3:1 rewritten to the GMCH size; CTG_STOLEN_RESERVED.
  {
    IntelMemDevice d = make_device(Platform::G4x);
    d.mobile = true;
    IntelMemRig rig(d);
    RegisterModel bridge("bridge", 256), dev("dev", 256);
    bridge.define(0x52).width(2).reset_value((0xbu << 8) | (0x5u << 4));   // 2 MiB (VT-d) GTT, 32 MiB stolen
    dev.define(0x5c).reset_value(0x7e000000);
    rig.gt.regs.poke(0x2020, 0xdead0001);
    rig.gt.regs.poke(0x20c4, 0x3);
    rig.gt.regs.poke(0x10034, ((0x7f000000u >> 16) & 0xfff0u) | 1);   // reserved from 0x7f000000
    StolenSources s;
    s.bridge = &bridge;
    s.device = &dev;
    StolenLayout out;
    CHECK(probe_stolen(d, rig.uncore, s, &out) == MemStatus::Ok);
    CHECK(rig.gt.regs.wrote_in_order({{0x20c4, 0x2}, {0x2020, 0xdead0001u | (4u << 1)}}));
    CHECK(out.reserved_base == 0x7f000000 && out.reserved_bytes == 0x7e000000 + 32 * MiB - 0x7f000000);
    CHECK(out.allocatable_bytes() == 16 * MiB);
    // Desktop G45 reads ELK_STOLEN_RESERVED instead (here disabled).
    IntelMemRig desk(Platform::G4x);
    CHECK(probe_stolen(desk.device, desk.uncore, s, &out) == MemStatus::Ok);
    CHECK(out.reserved_bytes == 0);
    CHECK(desk.gt.regs.read_count(0x10048) == 1 && desk.gt.regs.read_count(0x10034) == 0);
    // An unknown GTT code.
    bridge.poke(0x52, 0x2u << 8);
    CHECK(probe_stolen(d, rig.uncore, s, &out) == MemStatus::Invalid);
  }
}

StolenLayout probe_gen6(Platform p, uint16_t control, uint32_t bsm, uint64_t reserved, MemStatus* st, IntelMemDevice* dev_override = nullptr) {
  IntelMemDevice d = dev_override ? *dev_override : make_device(p);
  IntelMemRig rig(d);
  RegisterModel dev("dev", 256);
  dev.define(0x50).width(2).reset_value(control);
  dev.define(0x5c).reset_value(bsm);
  dev.define(0xc0).reset_value(bsm);
  dev.define(0xc4).reset_value(0);
  rig.gt.regs.poke(0x1082c0, static_cast<uint32_t>(reserved));
  rig.gt.regs.poke(0x1082c4, static_cast<uint32_t>(reserved >> 32));
  StolenSources s;
  s.device = &dev;
  StolenLayout out;
  *st = probe_stolen(d, rig.uncore, s, &out);
  return out;
}

void test_reserved_areas() {
  MemStatus st;
  const uint32_t base = 0x80000000;
  // Sandy Bridge: base 31:20, size 5:4.
  StolenLayout l = probe_gen6(Platform::SandyBridge, (2u << 8) | (2u << 3), base, (base + 64 * MiB - 256 * KiB) | (2u << 4) | 1, &st);
  CHECK(st == MemStatus::Ok);
  CHECK(l.stolen_bytes == 64 * MiB && l.gtt_bytes == 2 * MiB);
  // 0x83f00000 + 256 KiB: base bits 31:20 of 0x83fc0000 are 0x83f00000.
  CHECK(l.reserved_base == 0x83f00000 && l.reserved_bytes == 256 * KiB);
  // Ivy Bridge: base 31:18, size bit 5.
  l = probe_gen6(Platform::IvyBridge, (2u << 8) | (2u << 3), base, (base + 64 * MiB - 256 * KiB) | (1u << 5) | 1, &st);
  CHECK(st == MemStatus::Ok && l.reserved_base == base + 64 * MiB - 256 * KiB && l.reserved_bytes == 256 * KiB);
  // Valleyview: 1 MiB at the top, whatever the base field.
  l = probe_gen6(Platform::Valleyview, (2u << 8) | (2u << 3), base, 0, &st);
  CHECK(st == MemStatus::Ok && l.reserved_bytes == 0);   // disabled
  l = probe_gen6(Platform::Valleyview, (2u << 8) | (2u << 3), base, 0x12300001, &st);
  CHECK(l.reserved_base == base + 63 * MiB && l.reserved_bytes == MiB);
  // Broadwell: to the top.
  l = probe_gen6(Platform::Broadwell, (2u << 8) | (3u << 6), base, (base + 60 * MiB) | 1, &st);
  CHECK(st == MemStatus::Ok && l.reserved_bytes == 4 * MiB && l.allocatable_bytes() == 60 * MiB);
  // Disabled.
  l = probe_gen6(Platform::Skylake, (2u << 8) | (3u << 6), base, base + 60 * MiB, &st);
  CHECK(l.reserved_bytes == 0 && l.allocatable_bytes() == 64 * MiB);
  // Cherryview, Broxton: size bits 8:7.
  l = probe_gen6(Platform::Broxton, (2u << 8) | (3u << 6), base, (base + 56 * MiB) | (3u << 7) | 1, &st);
  CHECK(l.reserved_base == base + 56 * MiB && l.reserved_bytes == 8 * MiB);
  // Gen 11: 64 bits.
  l = probe_gen6(Platform::IceLake, (2u << 8) | (3u << 6), base, (uint64_t{base} + 62 * MiB) | (1u << 7) | 1, &st);
  CHECK(st == MemStatus::Ok && l.reserved_base == base + 62 * MiB && l.reserved_bytes == 2 * MiB && l.wopcm_bytes == 0);
  // Gen 12: the WOPCM size from bits 9:7.
  l = probe_gen6(Platform::TigerLake, (2u << 8) | (3u << 6), base, (uint64_t{base} + 60 * MiB) | (2u << 7) | 1, &st);
  CHECK(l.wopcm_bytes == 4 * MiB && l.reserved_bytes == 4 * MiB);
  // A reserved area outside stolen memory: stolen memory is not used.
  l = probe_gen6(Platform::Skylake, (2u << 8) | (3u << 6), base, 0x10000001, &st);
  CHECK(st == MemStatus::Ok && !l.stolen_usable && l.allocatable_bytes() == 0);
  l = probe_gen6(Platform::IvyBridge, (2u << 8) | (2u << 3), base, (base + 64 * MiB - 256 * KiB) | 1, &st);
  CHECK(st == MemStatus::Ok && !l.stolen_usable);   // 1 MiB from 256 KiB below the top: past the end
  // VT-d before gen 8 makes stolen unusable; from gen 8 it does not.
  IntelMemDevice snb = make_device(Platform::SandyBridge);
  snb.vtd_active = true;
  l = probe_gen6(Platform::SandyBridge, (2u << 8) | (2u << 3), base, 0, &st, &snb);
  CHECK(st == MemStatus::Ok && !l.stolen_usable);
  IntelMemDevice skl = make_device(Platform::Skylake);
  skl.vtd_active = true;
  l = probe_gen6(Platform::Skylake, (2u << 8) | (3u << 6), base, 0, &st, &skl);
  CHECK(l.stolen_usable);
  // A dead config space.
  {
    IntelMemRig rig(Platform::Skylake);
    RegisterModel dev("dev", 256);
    dev.set_dead(true);
    StolenSources s;
    s.device = &dev;
    StolenLayout out;
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Dead);
  }
}

void test_discrete_and_meteor_lake() {
  // DG1: DSMBASE, local memory = BAR 2 length.
  {
    IntelMemRig rig(Platform::Dg1);
    RegisterModel dev("dev", 256);
    dev.define(0x50).width(2).reset_value(3u << 6);
    rig.gt.regs.poke(0x1080c0, 0xfc000000u | 0x5);
    rig.gt.regs.poke(0x1080c4, 0x0);
    StolenSources s;
    s.device = &dev;
    s.local_memory_bytes = 4 * GiB;
    StolenLayout out;
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Ok);
    CHECK(out.stolen_in_local_memory && out.stolen_base == 0xfc000000 && out.stolen_bytes == 64 * MiB);
    s.local_memory_bytes = 0;
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Invalid);
  }
  // DG2: local memory size from XEHP_TILE0_ADDR_RANGE, fixed 8 MiB GTT.
  {
    IntelMemRig rig(Platform::Dg2);
    rig.gt.regs.poke(0x4900, 16u << 8);
    rig.gt.regs.poke(0x1080c0, static_cast<uint32_t>((16 * GiB - 128 * MiB) & 0xffffffffu));
    rig.gt.regs.poke(0x1080c4, static_cast<uint32_t>((16 * GiB - 128 * MiB) >> 32));
    StolenLayout out;
    CHECK(probe_stolen(rig.device, rig.uncore, StolenSources{}, &out) == MemStatus::Ok);
    CHECK(out.gtt_bytes == 8 * MiB && out.ggtt_bytes == 4 * GiB);
    CHECK(out.stolen_base == 16 * GiB - 128 * MiB && out.stolen_bytes == 128 * MiB);
  }
  // Meteor Lake: GGC, BAR 2 + 8 MiB, reserved = top - size, PSMI buffer on the media GT.
  {
    IntelMemRig rig(Platform::MeteorLake);
    IntelMemRig media(Platform::MeteorLake, true);
    rig.gt.regs.poke(0x108040, (0x2u << 8) | (3u << 6));   // 64 MiB stolen, 8 MiB GTT
    rig.gt.regs.poke(0x1082c0, (1u << 7) | 1);             // 2 MiB reserved
    const uint64_t bar2 = 0x4000000000ull;
    const uint64_t stolen_base = bar2 + 8 * MiB;
    const uint64_t psmi = stolen_base + 60 * MiB + 0x2a;   // low 6 bits are masked
    media.gt.regs.poke(0x380000 + 0x880c, static_cast<uint32_t>(psmi));
    media.gt.regs.poke(0x380000 + 0x8810, static_cast<uint32_t>(psmi >> 32));
    StolenSources s;
    s.bar2_base = bar2;
    s.media = &media.uncore;
    StolenLayout out;
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Ok);
    CHECK(out.stolen_through_bar2 && !out.direct_stolen_access);
    CHECK(out.stolen_base == stolen_base && out.stolen_bytes == 64 * MiB);
    CHECK(out.reserved_base == stolen_base + 60 * MiB && out.reserved_bytes == 4 * MiB);   // the PSMI buffer moved it down
    // Wa_22018444074: direct access at GSMBASE.
    rig.gt.regs.poke(0x138914, 1);
    rig.gt.regs.poke(0x108100, 0x7a000000u | 0x123);
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Ok);
    CHECK(out.direct_stolen_access && !out.stolen_through_bar2);
    CHECK(out.gsm_base == 0x7a000000 && out.stolen_base == 0x7a000000 + 8 * MiB);
    // GGC must read 3 in bits 7:6.
    rig.gt.regs.poke(0x108040, 0x2u << 8);
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Invalid);
    rig.gt.regs.set_dead(true);
    CHECK(probe_stolen(rig.device, rig.uncore, s, &out) == MemStatus::Dead);
  }
}

void test_truncated_and_flipped_words() {
  // Every single-bit flip of a valid control word decodes to a size or Invalid, never anything else (and never crashes).
  const Platform platforms[] = {Platform::I830, Platform::I85x, Platform::G33, Platform::I965G, Platform::G4x, Platform::SandyBridge,
                                Platform::Broadwell, Platform::Cherryview, Platform::Skylake, Platform::MeteorLake};
  for (const Platform p : platforms) {
    const IntelMemDevice d = make_device(p);
    for (uint32_t bit = 0; bit < 32; ++bit) {
      const uint32_t word = (0x2u << 8) | (3u << 6) | (1u << bit);
      uint64_t a = 0, b = 0;
      const MemStatus s1 = decode_stolen_size(d, word, &a);
      const MemStatus s2 = decode_gtt_size(d, word, word, 64 * MiB, &b);
      CHECK(s1 == MemStatus::Ok || s1 == MemStatus::Invalid);
      CHECK(s2 == MemStatus::Ok || s2 == MemStatus::Invalid);
      CHECK(a <= 8 * GiB && b <= 8 * MiB);
    }
  }
}

}  // namespace

int main() {
  test_stolen_size_rows();
  test_gtt_size_rows();
  test_gen2_probes();
  test_gen3_to_5();
  test_reserved_areas();
  test_discrete_and_meteor_lake();
  test_truncated_and_flipped_words();
  if (g_failed) {
    printf("IntelMemStolenTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemStolenTest: all passed\n");
  return 0;
}
