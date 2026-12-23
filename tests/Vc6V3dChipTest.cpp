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

// The V3D compatibles, the windows and interrupts taken from a node, the identification words and the revision rules of
// docs/Hardware/Broadcom/VideoCoreVIandVII.md sections 1, 4 and 7.1; and spot checks of the generated register header against the document.
#include <stdio.h>
#include <string.h>
#include "FakePlatformBus.hpp"
#include "FakeVc6V3dHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dRegisters.hpp"

using namespace hardware::vc6_v3d;
using drivertest::FakePlatformBus;
using hardware::driver::PlatformReferenceKind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// The generated constants against values read off the document by hand.
void test_registers() {
  CHECK(reg::kHubIdent1 == 0x00c && reg::kHubIntMskClr == 0x064);
  CHECK(reg::kTfuIcfg.at(42) == 0x408 && reg::kTfuIcfg.at(71) == 0x708 && reg::kTfuIoc.at(42) == reg::kNone && reg::kTfuIoc.at(71) == 0x71c);
  CHECK(reg::kTfuCoef3.at(42) == 0x430 && reg::kTfuCoef3.at(71) == 0x734 && reg::kTfuIos.at(71) == 0x724);
  CHECK(reg::kMmuCtl == 0x1200 && reg::kMmuDebugInfo == 0x1238 && reg::kMmuVioAddr == 0x1234 && reg::kMmucControl == 0x1000);
  CHECK(reg::kMmuCtlTlbClearing == (1u << 7) && reg::kMmuCtlPtInvalidAbort == (1u << 19) && reg::kMmuCtlCapExceededInt == (1u << 25));
  CHECK(reg::kMmuCtlWriteViolationStatus == (1u << 12) && reg::kMmucControlFlushing == (1u << 2));
  CHECK(reg::kMmucControlClearBit.at(42) == 3 && reg::kMmucControlClearBit.at(71) == 11);
  CHECK(reg::kSmsTeeCs == 0x400 && reg::kSmsCs_State.mask() == 0xF && reg::kSmsCs_PowerOff.mask() == (1u << 30) && reg::kSmsCs_SeqPc.shift == 10);
  CHECK(reg::kSmsStatePoweredOff == 0xd && reg::kSmsStateResetting == 0xb && reg::kSmsStateResetRequest == 4);
  CHECK(reg::kCoreIntCsddone.at(42) == 7 && reg::kCoreIntCsddone.at(71) == 6 && reg::kCoreIntGmpv.at(71) == reg::kNone);
  CHECK(reg::kCleCt0qea == 0x168 && reg::kCleCt1qea == 0x16c && reg::kCleCt0qms == 0x174 && reg::kCleCt1ra == 0x11c);
  CHECK(reg::kPtbBpos == 0x30c && reg::kCorePctr0 == 0x680 && reg::kCorePctrSrc == 0x660 && reg::kCoreOverflow == 0x658);
  CHECK(reg::kGmpCfg.at(42) == 0x804 && reg::kGmpCfg.at(71) == 0x604 && reg::kGmpStatus_WrCount.shift == 24 && reg::kGmpStatus_WrCount.bits == 7);
  CHECK(reg::kCsdQueuedCfg0.at(42) == 0x904 && reg::kCsdQueuedCfg0.at(71) == 0x930 && reg::kCsdQueuedCfg7.at(71) == 0x94c);
  CHECK(reg::kCsdCurrentCfg4.at(42) == 0x930 && reg::kCsdCurrentCfg4.at(71) == 0x968 && reg::kCsdCurrentId1.at(71) == 0x97c);
  CHECK(reg::kCoreErrStat == 0xf20 && reg::kCoreL2tcactl_Tmuwcf.mask() == (1u << 8) && reg::kCoreL2tcactl_L2tflm.mask() == 6);
  CHECK(reg::kPteValid == (1u << 28) && reg::kPteWriteable == (1u << 29) && reg::kPtePfn.mask() == 0x00FFFFFF);
  CHECK(reg::kCounterSourceMask.at(42) == 0x7F && reg::kCounterCycleSource.at(42) == 32 && reg::kCounterCycleSource.at(71) == 0);
  CHECK(counters::kSources42Count == 87 && counters::kSources71Count == 93);
  CHECK(strcmp(counters::kSources42[32].name, "cycle-count") == 0);
  CHECK(sizeof(reg::kAxiClients4x) / sizeof(reg::kAxiClients4x[0]) == 8 && sizeof(reg::kAxiClients71) / sizeof(reg::kAxiClients71[0]) == 9);
}

FakePlatformBus::Device pi4_node() {
  FakePlatformBus::Device d = FakePlatformBus::make("gpu@7ec00000", "brcm,2711-v3d");
  FakePlatformBus::add_range(d, "hub", 0xfec00000, 0x4000);
  FakePlatformBus::add_range(d, "core0", 0xfec04000, 0x4000);
  FakePlatformBus::add_interrupt(d, "", 74 + 32);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::PowerDomain, "", 10, {1});
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Reset, "", 10, {0});
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "", 11, {5});
  return d;
}

void test_node() {
  FakePlatformBus::Device d = pi4_node();
  const Vc6V3dChipInfo* chip = chip_for(d);
  CHECK(chip && chip->soc == Vc6V3dSoc::Bcm2711 && chip->version == 42 && chip->shared_interrupt);
  Vc6V3dNodeResources r;
  CHECK(parse_node(d, *chip, &r) == NodeError::None);
  CHECK(r.hub && r.hub->base == 0xfec00000 && r.core && r.core->base == 0xfec04000 && !r.sms && !r.gca && !r.bridge);
  CHECK(r.hub_interrupt && r.hub_interrupt->number == 106 && !r.core_interrupt && r.has_reset && r.has_clock && r.has_power_domain);

  // A second, more specific compatible first: the table row of the first compatible that is known.
  FakePlatformBus::Device two = pi4_node();
  two.compatible[1].assign("brcm,2711-v3d");
  two.compatible[0].assign("vendor,board-v3d");
  two.compatible_count = 2;
  CHECK(chip_for(two) == chip);
  FakePlatformBus::Device none = FakePlatformBus::make("gpu@0", "brcm,2835-v3d");
  CHECK(chip_for(none) == nullptr);

  // BCM2712: sms required, two interrupts.
  FakePlatformBus::Device p5 = FakePlatformBus::make("gpu@1002000000", "brcm,2712-v3d");
  FakePlatformBus::add_range(p5, "hub", 0x1002000000, 0x4000);
  FakePlatformBus::add_range(p5, "core0", 0x1002008000, 0x6000);
  FakePlatformBus::add_interrupt(p5, "", 250 + 32);
  FakePlatformBus::add_interrupt(p5, "", 249 + 32);
  chip = chip_for(p5);
  CHECK(chip && chip->version == 71);
  CHECK(parse_node(p5, *chip, &r) == NodeError::NoSms);
  FakePlatformBus::add_range(p5, "sms", 0x1002030800, 0x700);
  CHECK(parse_node(p5, *chip, &r) == NodeError::None && r.sms && r.sms->bytes == 0x700 && r.core_interrupt && r.core_interrupt->number == 281);
  FakePlatformBus::Device small = p5;
  small.ranges[2].bytes = 0x100;
  CHECK(parse_node(small, *chip, &r) == NodeError::WindowTooSmall);

  // BCM7268: gca, and the bridge because there is no reset controller.
  FakePlatformBus::Device stb = FakePlatformBus::make("v3d@f1200000", "brcm,7268-v3d");
  FakePlatformBus::add_range(stb, "hub", 0xf1200000, 0x4000);
  FakePlatformBus::add_range(stb, "core0", 0xf1208000, 0x4000);
  FakePlatformBus::add_interrupt(stb, "", 78);
  FakePlatformBus::add_interrupt(stb, "", 77);
  chip = chip_for(stb);
  CHECK(chip && chip->version == 33 && chip->needs_gca);
  CHECK(parse_node(stb, *chip, &r) == NodeError::NoGca);
  FakePlatformBus::add_range(stb, "gca", 0xf1204100, 0x100);
  CHECK(parse_node(stb, *chip, &r) == NodeError::NoBridge);
  FakePlatformBus::add_range(stb, "bridge", 0xf1204000, 0x100);
  CHECK(parse_node(stb, *chip, &r) == NodeError::None && r.gca && r.bridge && r.bridge->base == 0xf1204000);
  // With a reset controller the bridge is not taken (section 7.1 step 2).
  FakePlatformBus::Device stb_reset = stb;
  FakePlatformBus::add_reference(stb_reset, PlatformReferenceKind::Reset, "", 3, {7});
  CHECK(parse_node(stb_reset, *chip, &r) == NodeError::None && !r.bridge);
  // BCM7278: no gca.
  FakePlatformBus::Device b7278 = FakePlatformBus::make("v3d@0", "brcm,7278-v3d");
  FakePlatformBus::add_range(b7278, "hub", 0x1000000, 0x4000);
  FakePlatformBus::add_range(b7278, "core0", 0x1008000, 0x4000);
  FakePlatformBus::add_range(b7278, "bridge", 0x1004000, 0x100);
  FakePlatformBus::add_interrupt(b7278, "", 1);
  chip = chip_for(b7278);
  CHECK(chip && chip->version == 41 && !chip->needs_gca && parse_node(b7278, *chip, &r) == NodeError::None && r.bridge && !r.gca);

  // Missing pieces.
  FakePlatformBus::Device no_irq = pi4_node();
  no_irq.interrupt_count = 0;
  CHECK(parse_node(no_irq, *chip_for(no_irq), &r) == NodeError::NoInterrupt);
  FakePlatformBus::Device no_hub = pi4_node();
  no_hub.ranges[0].name.assign("hab");
  CHECK(parse_node(no_hub, *chip_for(no_hub), &r) == NodeError::NoHub);
  FakePlatformBus::Device no_core = pi4_node();
  no_core.ranges[1].name.assign("");
  CHECK(parse_node(no_core, *chip_for(no_core), &r) == NodeError::NoCore);
  FakePlatformBus::Device tiny = pi4_node();
  tiny.ranges[0].bytes = 0x1000;
  CHECK(parse_node(tiny, *chip_for(tiny), &r) == NodeError::WindowTooSmall);
  for (int e = 0; e <= static_cast<int>(NodeError::NoInterrupt); ++e) CHECK(strcmp(node_error_name(static_cast<NodeError>(e)), "?") != 0);
}

void test_identity() {
  // A 7.1.6 part with compat_rev 4: the words built by the model helper from the document's field positions.
  drivertest::Vc6V3dIdentWords w = drivertest::vc6_ident_words(7, 1, 1, 6, 4);
  Vc6V3dIdentity id = decode_identity(w.hub1, w.hub2, w.hub3, w.core0, w.core1, w.core2);
  CHECK(id.tver == 7 && id.rev == 1 && id.version() == 71 && id.core_version() == 71 && id.cores == 1 && id.with_mmu && id.with_tfu);
  CHECK(id.ip_revision == 6 && id.compat_revision == 4 && id.slices == 2 && id.qpus_per_slice == 4 && id.qpus() == 8 && id.tmus_per_slice == 1);
  CHECK(id.semaphores == 16 && id.vpm_size_field == 4 && id.vpm_bytes() == 32 * 1024 && id.l3c_kib == 0 && !id.with_l3c);
  const Vc6V3dChipInfo& p5 = kChips[3];
  CHECK(check_identity(id, p5) == IdentityError::None);
  Vc6V3dFeatures f = features_of(id);
  CHECK(f.csd_cfg4_is_batch_count && f.float_unpack_max0 && f.unpack_saturate && !f.draw_index_record && f.gfxh1461_fixed);
  CHECK(!f.needs_default_attributes && f.has_csd && f.has_tfu && f.has_perfmon && !f.has_gca && f.has_sms && !f.misccfg_ovrtmuout);
  CHECK(!f.l2t_flush_wait_before_clean && f.counter_sources == 93 && f.render_targets == 8 && f.max_framebuffer == 7680);
  CHECK(f.clipper_xy_granularity == 64 && f.cle_readahead == 1024 && f.mmu_cache_clear_bit == 11);

  // Revision boundaries of section 1.
  struct Case {
    uint32_t major, minor, rev, compat;
    bool cfg4_count, max0, sat, draw_index, h1461_fixed;
  };
  const Case cases[] = {
      {7, 1, 5, 9, false, false, true, false, true},
      {7, 1, 6, 3, true, false, true, false, true},
      {7, 1, 6, 4, true, true, true, false, true},
      {7, 1, 7, 0, true, true, true, false, true},
      {7, 1, 10, 0, true, true, true, true, true},
      {4, 2, 14, 0, false, false, false, false, false},
      {4, 1, 0, 0, false, false, false, false, false},
      {3, 3, 0, 0, false, false, false, false, false},
  };
  for (const Case& c : cases) {
    w = drivertest::vc6_ident_words(c.major, c.minor, 1, c.rev, c.compat);
    f = features_of(decode_identity(w.hub1, w.hub2, w.hub3, w.core0, w.core1, w.core2));
    CHECK(f.csd_cfg4_is_batch_count == c.cfg4_count && f.float_unpack_max0 == c.max0 && f.unpack_saturate == c.sat);
    CHECK(f.draw_index_record == c.draw_index && f.gfxh1461_fixed == c.h1461_fixed);
  }
  CHECK(version_at_least(4, 5, 7, 4, 5, 7) && !version_at_least(4, 5, 6, 4, 5, 7) && version_at_least(4, 6, 0, 4, 5, 7) && !version_at_least(4, 3, 17, 4, 3, 18));
  // Per-version capabilities.
  w = drivertest::vc6_ident_words(4, 2, 1, 14, 0);
  f = features_of(decode_identity(w.hub1, w.hub2, w.hub3, w.core0, w.core1, w.core2));
  CHECK(f.counter_sources == 87 && f.render_targets == 4 && f.max_framebuffer == 4096 && f.clipper_xy_granularity == 256 && f.cle_readahead == 256);
  CHECK(f.needs_default_attributes && f.l2t_flush_wait_before_clean && f.mmu_cache_clear_bit == 3 && !f.has_sms && f.has_csd);
  w = drivertest::vc6_ident_words(4, 1, 1, 0, 0);
  f = features_of(decode_identity(w.hub1, w.hub2, w.hub3, w.core0, w.core1, w.core2));
  CHECK(f.counter_sources == 0 && f.has_csd && f.has_perfmon && !f.has_gca && !f.misccfg_ovrtmuout);
  w = drivertest::vc6_ident_words(3, 3, 1, 0, 0);
  f = features_of(decode_identity(w.hub1, w.hub2, w.hub3, w.core0, w.core1, w.core2));
  CHECK(f.counter_sources == 0 && !f.has_csd && !f.has_perfmon && f.has_gca && f.misccfg_ovrtmuout);

  // The checks.
  w = drivertest::vc6_ident_words(4, 2, 1, 14, 0);
  id = decode_identity(w.hub1, w.hub2, w.hub3, w.core0, w.core1, w.core2);
  CHECK(check_identity(id, kChips[2]) == IdentityError::None);
  CHECK(check_identity(id, kChips[3]) == IdentityError::VersionMismatch);
  Vc6V3dIdentity bad = decode_identity(w.hub1, w.hub2, w.hub3, w.core0 & 0x00FFFFFF, w.core1, w.core2);
  CHECK(check_identity(bad, kChips[2]) == IdentityError::CoreMismatch);
  bad = decode_identity(w.hub1, w.hub2 & ~(1u << 8), w.hub3, w.core0, w.core1, w.core2);
  CHECK(check_identity(bad, kChips[2]) == IdentityError::NoMmu);
  bad = decode_identity(w.hub1 & ~0xF00u, w.hub2, w.hub3, w.core0, w.core1, w.core2);
  CHECK(check_identity(bad, kChips[2]) == IdentityError::NoCores);
  bad = decode_identity(~0u, ~0u, ~0u, ~0u, ~0u, ~0u);
  CHECK(check_identity(bad, kChips[2]) == IdentityError::NoAnswer);
  bad = decode_identity(0, 0, 0, 0, 0, 0);
  CHECK(check_identity(bad, kChips[2]) == IdentityError::NoAnswer);
  for (int e = 0; e <= static_cast<int>(IdentityError::NoCores); ++e) CHECK(strcmp(identity_error_name(static_cast<IdentityError>(e)), "?") != 0);

  // read_identity through a register model.
  drivertest::FakeVc6V3dHardware hw(71);
  id = read_identity(hw.hub, hw.core);
  CHECK(id.version() == 71 && check_identity(id, kChips[3]) == IdentityError::None);
  CHECK(hw.hub.violations().empty() && hw.core.violations().empty());
}

}  // namespace

int main() {
  test_registers();
  test_node();
  test_identity();
  if (g_failed) {
    printf("Vc6V3dChipTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dChipTest: all passed\n");
  return 0;
}
