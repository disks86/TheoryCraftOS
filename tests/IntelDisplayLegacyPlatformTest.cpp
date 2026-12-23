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

// Identification of the Intel legacy display (DisplayLegacy.md sections 1, 3.3, 4.1, 6.1): every PCI ID of section 1.2, the capability
// table, PCH detection on a fake bus (real and virtual PCHs), the fuses against a register model, register addressing per platform,
// and spot checks of the generated register and table headers against the document's prose.
#include <stdint.h>
#include <initializer_list>
#include <stdio.h>
#include "FakeIntelDisplayLegacyPci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTables.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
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
  if (!chip.has_value()) {
    printf("FAILED: 0x%04X not identified\n", id);
    __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);
    return Chip{};
  }
  return *chip;
}

static bool is(uint16_t id, Platform platform) {
  const Optional<Chip> chip = identify(0x8086, id);
  return chip.has_value() && chip->platform == platform && chip->device_id == id;
}

static void test_identify() {
  struct Row {
    uint16_t id;
    Platform platform;
    bool mobile;
  };
  const Row rows[] = {
      {0x3577, Platform::I830, true},        {0x2562, Platform::I845G, false},     {0x3582, Platform::I85x, true},
      {0x358E, Platform::I85x, true},        {0x2572, Platform::I865G, false},     {0x2582, Platform::I915G, false},
      {0x258A, Platform::I915G, false},      {0x2592, Platform::I915GM, true},     {0x2772, Platform::I945G, false},
      {0x27A2, Platform::I945GM, true},      {0x27AE, Platform::I945GM, true},     {0x2972, Platform::I965G, false},
      {0x2982, Platform::I965G, false},      {0x2992, Platform::I965G, false},     {0x29A2, Platform::I965G, false},
      {0x29B2, Platform::G33, false},        {0x29C2, Platform::G33, false},       {0x29D2, Platform::G33, false},
      {0x2A02, Platform::I965GM, true},      {0x2A12, Platform::I965GM, true},     {0x2A42, Platform::GM45, true},
      {0x2E02, Platform::G45, false},        {0x2E12, Platform::G45, false},       {0x2E22, Platform::G45, false},
      {0x2E32, Platform::G45, false},        {0x2E42, Platform::G45, false},       {0x2E92, Platform::G45, false},
      {0xA001, Platform::Pineview, false},   {0xA011, Platform::Pineview, true},   {0x0042, Platform::Ironlake, false},
      {0x0046, Platform::Ironlake, true},    {0x0102, Platform::SandyBridge, false}, {0x010A, Platform::SandyBridge, false},
      {0x0112, Platform::SandyBridge, false}, {0x0122, Platform::SandyBridge, false}, {0x0106, Platform::SandyBridge, true},
      {0x0116, Platform::SandyBridge, true}, {0x0126, Platform::SandyBridge, true}, {0x0156, Platform::IvyBridge, true},
      {0x0166, Platform::IvyBridge, true},   {0x0152, Platform::IvyBridge, false}, {0x015A, Platform::IvyBridge, false},
      {0x0162, Platform::IvyBridge, false},  {0x016A, Platform::IvyBridge, false}, {0x0F30, Platform::Valleyview, true},
      {0x0F31, Platform::Valleyview, true},  {0x0F32, Platform::Valleyview, true}, {0x0F33, Platform::Valleyview, true},
      {0x22B0, Platform::Cherryview, true},  {0x22B1, Platform::Cherryview, true}, {0x22B2, Platform::Cherryview, true},
      {0x22B3, Platform::Cherryview, true},
  };
  for (const Row& row : rows) {
    const Chip chip = chip_of(row.id);
    CHECK(chip.platform == row.platform);
    CHECK(chip.mobile == row.mobile);
    CHECK(!chip.ult && !chip.ulx);
    CHECK(chip.pch == Pch::None);
  }
  // Haswell patterns: 04x2/6/A/B/E, 0C and 0D high bytes, x = 0..2.
  for (uint16_t high : {0x04, 0x0C, 0x0D}) {
    for (uint16_t x = 0; x <= 2; ++x) {
      for (uint16_t low : {0x2, 0x6, 0xA, 0xB, 0xE}) {
        const uint16_t id = static_cast<uint16_t>(high << 8 | x << 4 | low);
        CHECK(is(id, Platform::Haswell));
        CHECK(!chip_of(id).ult && !chip_of(id).ulx);
      }
    }
  }
  for (uint16_t id : {0x0A02, 0x0A06, 0x0A0A, 0x0A0B, 0x0A12, 0x0A16, 0x0A1A, 0x0A1B, 0x0A22, 0x0A26, 0x0A2A, 0x0A2B, 0x0A2E}) {
    CHECK(is(id, Platform::Haswell));
    CHECK(chip_of(id).ult && !chip_of(id).ulx);
  }
  for (uint16_t id : {0x0A0E, 0x0A1E}) {
    CHECK(is(id, Platform::Haswell));
    CHECK(chip_of(id).ulx && !chip_of(id).ult);
  }
  for (uint16_t x = 0; x <= 3; ++x) {
    for (uint16_t low : {0x2, 0x6, 0xA, 0xB, 0xD, 0xE}) {
      const uint16_t id = static_cast<uint16_t>(0x1600 | x << 4 | low);
      CHECK(is(id, Platform::Broadwell));
      CHECK(chip_of(id).ult == (low == 0x6 || low == 0xB));
      CHECK(chip_of(id).ulx == (low == 0xE));
    }
  }
  // Not in the table.
  for (uint16_t id : {0x0000, 0xFFFF, 0x2A32, 0x0432, 0x0A0D, 0x0A32, 0x0A3E, 0x1614, 0x1642, 0x0F34, 0x22B4, 0x0403, 0x0E12, 0x0D3E}) {
    CHECK(!identify(0x8086, id).has_value());
  }
  CHECK(!identify(0x10DE, 0x2562).has_value());
  CHECK(!identify(0xFFFF, 0xFFFF).has_value());

  // Section 1.1 classification.
  CHECK(display_generation(Platform::I865G) == 2 && display_generation(Platform::Pineview) == 3 && display_generation(Platform::GM45) == 4);
  CHECK(display_generation(Platform::Valleyview) == 7 && display_generation(Platform::Cherryview) == 8 && display_generation(Platform::Haswell) == 7);
  CHECK(is_gmch(Platform::Valleyview) && is_gmch(Platform::Cherryview) && is_gmch(Platform::GM45) && !is_gmch(Platform::Ironlake));
  CHECK(is_pch_split(Platform::Ironlake) && is_pch_split(Platform::Broadwell) && !is_pch_split(Platform::Cherryview));
  CHECK(is_ddi(Platform::Haswell) && is_ddi(Platform::Broadwell) && !is_ddi(Platform::IvyBridge));
  CHECK(is_gen3(Platform::Pineview) && is_gen3(Platform::G33) && !is_gen3(Platform::I965G) && is_gen4(Platform::G45));
}

static void test_capabilities() {
  const Capabilities i830 = capabilities(chip_of(0x3577));
  CHECK(i830.pipes == 2 && i830.pipes_always_on && i830.overlay && i830.overlay_needs_physical && i830.cursor_needs_physical);
  CHECK(i830.outputs == (kOutputDvoA | kOutputDvoB | kOutputDvoC | kOutputLvds | kOutputVga));
  CHECK(i830.gamma == GammaHardware::Legacy10ValueSlope && i830.cursor_max == 64 && !i830.frame_counter && i830.gt_reset_clobbers_display);
  const Capabilities i845 = capabilities(chip_of(0x2562));
  CHECK(i845.pipes == 1 && i845.cursor == CursorType::I845 && i845.cursor_max == 64 && i845.gamma == GammaHardware::Legacy8Only && !i845.fbc);
  const Capabilities i865 = capabilities(chip_of(0x2572));
  CHECK(i865.pipes == 1 && i865.cursor == CursorType::I845 && i865.cursor_max == 512 && i865.fbc);
  CHECK(capabilities(chip_of(0x3582)).fbc && capabilities(chip_of(0x3582)).cursor_needs_physical);
  const Capabilities i915g = capabilities(chip_of(0x2582));
  CHECK(i915g.cursor_max == 64 && !i915g.gmch_hotplug && !i915g.fbc && (i915g.outputs & kOutputLvds) == 0 && i915g.frame_counter);
  const Capabilities i915gm = capabilities(chip_of(0x2592));
  CHECK((i915gm.outputs & (kOutputLvds | kOutputTv)) == (kOutputLvds | kOutputTv) && i915gm.fbc && i915gm.gamma == GammaHardware::Legacy10ValueSlope);
  CHECK(capabilities(chip_of(0x2772)).gmch_hotplug && capabilities(chip_of(0x2772)).cursor_max == 256);
  const Capabilities g33 = capabilities(chip_of(0x29C2));
  CHECK(g33.overlay && !g33.overlay_needs_physical && !g33.cursor_needs_physical && g33.gamma == GammaHardware::Legacy8Only);
  CHECK((capabilities(chip_of(0xA011)).outputs & kOutputLvds) != 0 && (capabilities(chip_of(0xA001)).outputs & kOutputLvds) == 0);
  const Capabilities i965gm = capabilities(chip_of(0x2A02));
  CHECK(i965gm.overlay && i965gm.fbc && i965gm.gamma == GammaHardware::Legacy10Fixed106 && i965gm.gt_reset_clobbers_display && !i965gm.frame_counter_32bit);
  const Capabilities g45 = capabilities(chip_of(0x2E22));
  CHECK(!g45.overlay && !g45.fbc && (g45.outputs & kOutputDpD) && g45.sprites_per_pipe == 1 && !g45.gt_reset_clobbers_display && g45.frame_counter_32bit);
  CHECK(capabilities(chip_of(0x2A42)).fbc && (capabilities(chip_of(0x2A42)).outputs & kOutputTv));
  CHECK(!capabilities(chip_of(0x0042)).fbc && capabilities(chip_of(0x0046)).fbc);
  CHECK(capabilities(chip_of(0x0042)).gamma == GammaHardware::Precision1024);
  const Capabilities ivb = capabilities(chip_of(0x0162));
  CHECK(ivb.pipes == 3 && ivb.fbc && ivb.gamma == GammaHardware::Precision1024Split && !ivb.edp_transcoder);
  const Capabilities vlv = capabilities(chip_of(0x0F31));
  CHECK(vlv.pipes == 2 && vlv.sprites_per_pipe == 2 && (vlv.outputs & kOutputDsiC) && vlv.gmch_hotplug);
  const Capabilities hsw = capabilities(chip_of(0x0412));
  CHECK(hsw.pipes == 3 && hsw.edp_transcoder && (hsw.outputs & kOutputDdiE) && hsw.fbc);
  const Capabilities chv = capabilities(chip_of(0x22B0));
  CHECK(chv.pipes == 3 && chv.gamma == GammaHardware::CherryviewCgm && (chv.outputs & kOutputVga) == 0 && (chv.outputs & kOutputDpD));
}

static void test_pch() {
  CHECK(pch_from_isa_bridge(0x3B07) == Pch::IbexPeak);
  CHECK(pch_from_isa_bridge(0x1C46) == Pch::CougarPoint);
  CHECK(pch_from_isa_bridge(0x1E55) == Pch::CougarPoint);
  CHECK(pch_from_isa_bridge(0x8C4F) == Pch::LynxPointH);
  CHECK(pch_from_isa_bridge(0x9C43) == Pch::LynxPointLp);
  CHECK(pch_from_isa_bridge(0x8CC4) == Pch::LynxPointH);
  CHECK(pch_from_isa_bridge(0x9CC3) == Pch::LynxPointLp);
  CHECK(pch_from_isa_bridge(0x2918) == Pch::None);
  CHECK(pch_from_isa_bridge(0x7000) == Pch::None);
  CHECK(is_virtual_pch(0x7110, 0, 0) && is_virtual_pch(0x7000, 0, 0));
  CHECK(is_virtual_pch(0x2918, 0x1AF4, 0x1100));
  CHECK(!is_virtual_pch(0x2918, 0x8086, 0x1100) && !is_virtual_pch(0x2918, 0x1AF4, 0x0001));
  CHECK(pch_by_generation(chip_of(0x0042)) == Pch::IbexPeak);
  CHECK(pch_by_generation(chip_of(0x0126)) == Pch::CougarPoint && pch_by_generation(chip_of(0x0166)) == Pch::CougarPoint);
  CHECK(pch_by_generation(chip_of(0x0A16)) == Pch::LynxPointLp && pch_by_generation(chip_of(0x161E)) == Pch::LynxPointLp);
  CHECK(pch_by_generation(chip_of(0x0412)) == Pch::LynxPointH && pch_by_generation(chip_of(0x1612)) == Pch::LynxPointH);
  CHECK(pch_by_generation(chip_of(0x2E22)) == Pch::None);

  {  // A real Cougar Point behind other devices; a non-Intel ISA bridge first is ignored.
    FakePci bus;
    bus.add(0, 0, 0, 0x8086, 0x0100, 0x06, 0x00);
    bus.add(0, 2, 0, 0x8086, 0x0126, 0x03, 0x00);
    bus.add(0, 30, 0, 0x1022, 0x1C46, 0x06, 0x01);
    bus.add(0, 31, 0, 0x8086, 0x1C49, 0x06, 0x01);
    CHECK(detect_pch(bus, chip_of(0x0126)) == Pch::CougarPoint);
    CHECK(bus.writes.empty());
  }
  {  // QEMU's Q35 bridge with the Red Hat/QEMU subsystem: picked by CPU generation.
    FakePci bus;
    bus.add(0, 31, 0, 0x8086, 0x2918, 0x06, 0x01);
    bus.set_config(0, 31, 0, 0x2C, 0x11001AF4);
    CHECK(detect_pch(bus, chip_of(0x0A16)) == Pch::LynxPointLp);
    CHECK(detect_pch(bus, chip_of(0x0412)) == Pch::LynxPointH);
    CHECK(detect_pch(bus, chip_of(0x0156)) == Pch::CougarPoint);
    CHECK(detect_pch(bus, chip_of(0x0046)) == Pch::IbexPeak);
  }
  {  // The same bridge without the QEMU subsystem: not a PCH.
    FakePci bus;
    bus.add(0, 31, 0, 0x8086, 0x2918, 0x06, 0x01);
    CHECK(detect_pch(bus, chip_of(0x0412)) == Pch::None);
  }
  {  // A P2X virtual bridge.
    FakePci bus;
    bus.add(0, 31, 0, 0x8086, 0x7110, 0x06, 0x01);
    CHECK(detect_pch(bus, chip_of(0x0112)) == Pch::CougarPoint);
  }
  {  // GMCH platforms never look.
    FakePci bus;
    bus.add(0, 31, 0, 0x8086, 0x1C49, 0x06, 0x01);
    CHECK(detect_pch(bus, chip_of(0x2E22)) == Pch::None);
    CHECK(bus.reads == 0);
  }
  {  // An empty bus.
    FakePci bus;
    CHECK(detect_pch(bus, chip_of(0x0042)) == Pch::None);
  }
}

static void test_fuses() {
  {  // GMCH: no fuse register is read.
    RegisterModel mmio("mmio", 0x200000);
    const Fuses fuses = read_fuses(mmio, chip_of(0x2E22));
    CHECK(!fuses.display_absent && !fuses.pipe_c_disabled);
    CHECK(mmio.accesses().empty());
  }
  {  // Ivy Bridge on CPT with the fuse lock set, pipe C fused off.
    RegisterModel mmio("mmio", 0x200000);
    mmio.poke(0x42014, reg::kIvbPipeCDisable);
    mmio.poke(0xC2014, reg::kSfuseStrapFuseLock);
    Chip chip = chip_of(0x0162);
    chip.pch = Pch::CougarPoint;
    const Fuses fuses = read_fuses(mmio, chip);
    CHECK(!fuses.display_absent && fuses.pipe_c_disabled);
    CHECK(fused_capabilities(chip, fuses).pipes == 2);
    CHECK(mmio.write_count() == 0);
  }
  {  // CPT with the fuse lock clear: no display.
    RegisterModel mmio("mmio", 0x200000);
    Chip chip = chip_of(0x0162);
    chip.pch = Pch::CougarPoint;
    const Fuses fuses = read_fuses(mmio, chip);
    CHECK(fuses.display_absent);
    const Capabilities caps = fused_capabilities(chip, fuses);
    CHECK(caps.pipes == 0 && caps.outputs == 0);
  }
  {  // Each disable bit alone.
    RegisterModel mmio("mmio", 0x200000);
    Chip chip = chip_of(0x0412);
    chip.pch = Pch::LynxPointH;
    mmio.poke(0x42014, reg::kIlkInternalDisplayDisable);
    CHECK(read_fuses(mmio, chip).display_absent);
    mmio.poke(0x42014, 0);
    mmio.poke(0xC2014, reg::kSfuseStrapDisplayDisabled);
    CHECK(read_fuses(mmio, chip).display_absent);
  }
  {  // Sandy Bridge: section 1.5 names Gen7/Gen8 only for the display-absent check.
    RegisterModel mmio("mmio", 0x200000);
    Chip chip = chip_of(0x0126);
    chip.pch = Pch::CougarPoint;
    mmio.poke(0x42014, reg::kIlkInternalDisplayDisable);
    CHECK(!read_fuses(mmio, chip).display_absent);
  }
  {  // Haswell straps: ports, CDCLK limit, 24 MHz WRPLL reference, port A with four lanes, CRT disabled.
    RegisterModel mmio("mmio", 0x200000);
    Chip chip = chip_of(0x0416);
    chip.pch = Pch::LynxPointH;
    mmio.poke(0x42014, reg::kHswCdclkLimit | reg::kHswCpuSscEnable);
    mmio.poke(0x42020, reg::kHswRefClkSelect);
    mmio.poke(0xC2014, reg::kSfuseStrapDdibDetected | reg::kSfuseStrapDdidDetected | reg::kSfuseStrapCrtDisabled);
    mmio.poke(0x64000, reg::kDdiInitDisplayDetected | reg::kDdiA4Lanes);
    const Fuses fuses = read_fuses(mmio, chip);
    CHECK(fuses.cdclk_limited && fuses.cpu_ssc_enabled && fuses.wrpll_ref_24mhz);
    CHECK(fuses.ddi_a_present && fuses.ddi_a_4_lanes && fuses.ddi_b_present && !fuses.ddi_c_present && fuses.ddi_d_present && fuses.crt_disabled);
    CHECK(wrpll_non_ssc_reference_khz(fuses) == 24000);
    const Capabilities caps = fused_capabilities(chip, fuses);
    CHECK(caps.outputs == (kOutputDdiA | kOutputDdiB | kOutputDdiD));
    CHECK(caps.pipes == 3);
    CHECK(mmio.write_count() == 0);
  }
  {  // A device that reads all-ones has every disable bit set: no display.
    RegisterModel mmio("mmio", 0x200000);
    mmio.set_dead(true);
    Chip chip = chip_of(0x1616);
    chip.pch = Pch::LynxPointLp;
    CHECK(read_fuses(mmio, chip).display_absent);
  }
  CHECK(wrpll_non_ssc_reference_khz(Fuses{}) == 135000);
  CHECK(pll_reference_khz(Platform::I85x) == 48000 && pll_reference_khz(Platform::G33) == 96000 && pll_reference_khz(Platform::GM45) == 96000);
  CHECK(pll_reference_khz(Platform::IvyBridge) == 120000 && pll_reference_khz(Platform::Cherryview) == 100000);
  CHECK(pll_reference_khz(Platform::Broadwell) == 2700000);
}

static void test_register_map() {
  const RegisterMap chv(chip_of(0x22B0));
  CHECK(chv.address(reg::kTransconf, kPipeC) == 0x1F4008);   // the example of section 4.1
  CHECK(chv.address(reg::kTransHtotal, kPipeC) == 0x180000 + 0x63000);
  CHECK(chv.address(reg::kDpll, kPipeB) == 0x186018 && chv.address(reg::kDpll, kPipeC) == 0x186030);
  CHECK(chv.cursor_offset(kPipeC) == 0x180000 + 0x60);
  CHECK(chv.address(reg::kPpControl, 1) == 0x1E1304);
  CHECK(chv.address(reg::kGmbus0) == 0x185100);
  CHECK(chv.pipes() == 3 && !chv.has_edp_transcoder());

  const RegisterMap ivb(chip_of(0x0162));
  CHECK(ivb.cursor_offset(kPipeB) == 0x1000 && ivb.cursor_offset(kPipeC) == 0x2000);
  CHECK(ivb.address(reg::kPpControl) == 0xC7204);
  CHECK(ivb.address(reg::kGmbus0) == 0xC5100);
  CHECK(ivb.address(reg::kTransconf, kPipeC) == 0x72008);
  CHECK(ivb.address(reg::kPchDpll, 1) == 0xC6018);

  const RegisterMap g45(chip_of(0x2E22));
  CHECK(g45.cursor_offset(kPipeB) == 0x40);
  CHECK(g45.address(reg::kGpio, 3) == 0x501C);
  CHECK(g45.address(reg::kPpControl) == 0x61204);
  CHECK(g45.address(reg::kFp0, kPipeB) == 0x6048);
  CHECK(g45.address(reg::kDpll, kPipeA) == 0x6014 && g45.address(reg::kDpllMd, kPipeB) == 0x6020);
  CHECK(g45.address(reg::kDspgamc, kPipeA, 0) == 0x701F4 && g45.address(reg::kDspgamc, kPipeB, 5) == 0x711E0);
  CHECK(g45.address(reg::kPalette, kPipeB, 2) == 0xA808);
  CHECK(g45.address(reg::kSwf0, 0, 3) == 0x7041C);

  const RegisterMap hsw(chip_of(0x0412));
  CHECK(hsw.has_edp_transcoder() && hsw.address(reg::kTransHtotal, kTranscoderEdp) == 0x6F000);
  CHECK(hsw.address(reg::kChickenTrans, kTranscoderEdp) == 0x420CC && hsw.address(reg::kChickenTrans, kTranscoderB) == 0x420C4);
  CHECK(hsw.address(reg::kDdiBufCtl, 4) == 0x64400);

  const RegisterMap i845(chip_of(0x2562));
  CHECK(i845.pipes() == 1);
  CHECK(i845.address(reg::kTransconf) == 0x70008);

  // Section 6.1 write rules.
  CHECK(pipestat_write_value(0x00420000, 0x0002) == 0x00420002);
  CHECK(pipestat_write_value(0x0042FFFF, 0) == 0x00420000);
  CHECK(pp_control_write_value(false, 0x0001) == 0xABCD0001 && pp_control_write_value(false, 0x12340008) == 0xABCD0008);
  CHECK(pp_control_write_value(true, 0xABCD0001) == 0x00000001);
}

static void test_generated_headers() {
  // Registers.md spot checks against the prose of DisplayLegacy.md.
  CHECK(reg::kLcpllCtl.offset == 0x130040 && reg::kLcpllCdSourceFclk == (1u << 21) && reg::kLcpllPllLock == (1u << 30));
  CHECK(reg::kTransconf.offset == 0x70008 && reg::kTransconf.base == reg::Base::Pipe);
  CHECK(reg::kPipesrc.offset == 0x6001C && reg::kPipesrc.base == reg::Base::Transcoder);
  CHECK(reg::kSfuseStrap.offset == 0xC2014 && reg::kFuseStrap.offset == 0x42014);
  CHECK(reg::kSbiCtlStat.offset == 0xC6008 && reg::kSbiResponseFail == 0x2);
  CHECK(reg::kDpllVcoEnable == 0x80000000u && reg::kFpCbTune == 0xC00000u);
  CHECK(reg::kRegisterCount > 500);
  // Tables.md.
  CHECK(sizeof(tables::kHswHdmi) / sizeof(tables::kHswHdmi[0]) == 12 && tables::kHswHdmiDefault == 6);
  CHECK(sizeof(tables::kBdwHdmi) / sizeof(tables::kBdwHdmi[0]) == 10 && tables::kBdwHdmiDefault == 7);
  CHECK(sizeof(tables::kHswDp) / sizeof(tables::kHswDp[0]) == 9);
  CHECK(sizeof(tables::kPineviewLatencies) / sizeof(tables::kPineviewLatencies[0]) == 30);
  CHECK(tables::kWrpllDefaultBudget == 1000);
}

int main() {
  test_identify();
  test_capabilities();
  test_pch();
  test_fuses();
  test_register_map();
  test_generated_headers();
  if (g_failed) {
    printf("IntelDisplayLegacyPlatformTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyPlatformTest: all passed\n");
  return 0;
}
