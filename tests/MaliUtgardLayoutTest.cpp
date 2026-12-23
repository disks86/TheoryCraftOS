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

// Mali Utgard identification and layout (MaliUtgardLayout, the generated register and counter tables): the unit bases of every model, the L2 and PMU
// domain of each unit, the compatibles, the VERSION decode, the interrupt names, and the unit discovery of 7.2 against the device model.
#include <stdint.h>
#include <stdio.h>
#include "FakeMaliUtgardGpu.hpp"
#include "FakePlatformBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardRegisters.hpp"

using namespace hardware;
using namespace hardware::mali_utgard;
using drivertest::FakeMaliUtgardGpu;
using drivertest::FakePlatformBus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_registers() {
  // Spot checks of the generated constants against the document's tables (Registers.md, MaliUtgard.md 5).
  CHECK(reg::kGpCmd == 0x20 && reg::kGpCmdSoftReset == 1u << 10 && reg::kGpCmdStopBus == 1u << 9 && reg::kGpCmdUpdatePlbuAlloc == 1u << 4);
  CHECK(reg::kGpIntStat == 0x30 && reg::kGpStatus == 0x68 && reg::kGpVersion == 0x6C && reg::kGpPerfCnt0Limit == 0x54);
  CHECK(reg::kGpIrqResetCompleted == 1u << 19 && reg::kGpIrqPtrArrayOutOfBounds == 1u << 22);
  // 5.1: MASK_ERROR = bits 2, 6, 9, 10, 11, 13, 14, 20, 21, 22; MASK_USED = bits 0, 1 and MASK_ERROR.
  CHECK(reg::kGpIrqMaskError == ((1u << 2) | (1u << 6) | (1u << 9) | (1u << 10) | (1u << 11) | (1u << 13) | (1u << 14) | (1u << 20) | (1u << 21) | (1u << 22)));
  CHECK(reg::kGpIrqMaskUsed == (reg::kGpIrqMaskError | 3u));
  CHECK(reg::kGpIrqMaskAll == 0x7FFFFFu - 0x78000u);   // bits 0-14 and 19-22
  // 5.2: PP MASK_ALL bits 0-12, MASK_ERROR bits 3, 4, 8, 9, 10, 11.
  CHECK(reg::kPpIrqMaskAll == 0x1FFFu);
  CHECK(reg::kPpIrqMaskError == ((1u << 3) | (1u << 4) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11)));
  CHECK(reg::kPpIrqMaskUsed == (reg::kPpIrqMaskError | 1u));
  CHECK(reg::kPpCtrl == 0x100C && reg::kPpCtrlSoftReset == 1u << 7 && reg::kPpCtrlStartRendering == 1u << 6 && reg::kPpIntRawstat == 0x1020);
  CHECK(reg::pp_wb(0) == 0x100 && reg::pp_wb(2) == 0x300 && reg::kWbPitch == 0x14 && reg::kWbWords == 12 && reg::kWbUnused2 == 0x2C);
  CHECK(reg::kMmuCommandHardReset == 6 && reg::kMmuCommandPageFaultDone == 5 && reg::kMmuIntStatus == 0x20 && reg::kMmuZapOneLine == 0x10);
  CHECK(reg::mmu_status_bus_id(0x7C0) == 0x1F && reg::kMmuStatusStallNotActive == 1u << 31);
  CHECK(reg::kL2PerfcntVal1 == 0x2C && reg::kL2ClearPage == 0x14 && reg::kL2Enable == 0x1C);
  CHECK(reg::kPmuSwDelay == 0x1C && reg::kPmuIntClear == 0x18 && reg::pmu_power_pp_mask(3) == 1u << 5);
  CHECK(reg::kDlbuPpEnableMask == 0x18 && reg::kBcastInterruptMask == 4);

  // Counters.md: 22 GP events... the table sizes and the two events of the checklist.
  CHECK(counters::kGpEventCount + counters::kPpEventCount + counters::kL2EventCount == 84);
  CHECK(counters::kL2PortEventCount == 9 && counters::l2_port_slave(4) == 0x60);
  bool vertices = false, polygons = false;
  for (const counters::Event& e : counters::kGpEvents) vertices |= e.number == counters::kGpVerticesProcessed;
  for (const counters::Event& e : counters::kPpEvents) polygons |= e.number == counters::kPpPolygonCount;
  CHECK(vertices && polygons);
  CHECK(!counters::kL2PortEvents[4].master && counters::kL2PortEvents[0].master);   // read hits only at slave ports
}

void test_layout() {
  CHECK(pp_base(Model::Mali400, 0) == 0x8000 && pp_base(Model::Mali400, 3) == 0xE000 && pp_base(Model::Mali400, 4) == 0);
  CHECK(pp_base(Model::Mali450, 4) == 0x28000 && pp_base(Model::Mali450, 7) == 0x2E000);
  CHECK(pp_mmu_base(Model::Mali400, 1) == 0x5000 && pp_mmu_base(Model::Mali450, 5) == 0x1D000 && pp_mmu_base(Model::Mali470, 4) == 0);
  CHECK(l2_base(Model::Mali400, 0) == 0x1000 && l2_base(Model::Mali400, 1) == 0);
  CHECK(l2_base(Model::Mali450, 0) == 0x10000 && l2_base(Model::Mali450, 1) == 0x1000 && l2_base(Model::Mali450, 2) == 0x11000);
  CHECK(l2_base(Model::Mali470, 0) == 0x1000 && l2_count(Model::Mali470) == 1);
  CHECK(pp_l2_index(Model::Mali400, 3) == 0 && pp_l2_index(Model::Mali450, 0) == 1 && pp_l2_index(Model::Mali450, 3) == 1);
  CHECK(pp_l2_index(Model::Mali450, 4) == 2 && pp_l2_index(Model::Mali450, 7) == 2 && pp_l2_index(Model::Mali470, 2) == 0);
  CHECK(max_pp(Model::Mali400) == 4 && max_pp(Model::Mali450) == 8 && max_pp(Model::Mali470) == 4);
  CHECK(region_bytes_needed(Model::Mali400, 0) == 0x9100 && region_bytes_needed(Model::Mali450, 0) == 0x17100);
  CHECK(region_bytes_needed(Model::Mali450, 7) == 0x2F100);

  // 5.6: the BCAST bit by PP base, the alias bases, nothing else.
  CHECK(bcast_bit_for_pp_base(0x08000).value_or(99) == 0 && bcast_bit_for_pp_base(0x0E000).value_or(99) == 3);
  CHECK(bcast_bit_for_pp_base(0x28000).value_or(99) == 4 && bcast_bit_for_pp_base(0x2E000).value_or(99) == 7);
  CHECK(bcast_bit_for_pp_base(0x20000).value_or(99) == 0 && bcast_bit_for_pp_base(0x26000).value_or(99) == 3);
  CHECK(!bcast_bit_for_pp_base(0x27000) && !bcast_bit_for_pp_base(0x30000) && !bcast_bit_for_pp_base(0x09000));

  // 5.5: the domains.
  CHECK(pmu_gp_domain(Model::Mali400) == 1 && pmu_l2_domain(Model::Mali400, 0) == 2 && pmu_pp_domain(Model::Mali400, 0) == 4 && pmu_pp_domain(Model::Mali400, 3) == 0x20);
  CHECK(pmu_l2_domain(Model::Mali450, 0) == 1 && pmu_l2_domain(Model::Mali450, 1) == 2 && pmu_l2_domain(Model::Mali450, 2) == 8);
  CHECK(pmu_pp_domain(Model::Mali450, 0) == 2 && pmu_pp_domain(Model::Mali450, 2) == 4 && pmu_pp_domain(Model::Mali450, 6) == 8);
  CHECK(pmu_pp_domain(Model::Mali470, 0) == 1 && pmu_pp_domain(Model::Mali470, 3) == 2 && pmu_l2_domain(Model::Mali470, 0) == 1);
}

void test_identification() {
  const Version v = decode_version(0x0B070101);
  CHECK(v.product_id == 0x0B07 && v.major == 1 && v.minor == 1);
  CHECK(gp_product(0x0A07) == Product::Mali200 && gp_product(0x0C07) == Product::Mali300 && gp_product(0x0B07) == Product::Mali400);
  CHECK(gp_product(0x0D07) == Product::Mali450 && gp_product(0x1234) == Product::Unknown);
  CHECK(pp_product(0xC807) == Product::Mali200 && pp_product(0xCE07) == Product::Mali300 && pp_product(0xCD07) == Product::Mali400);
  CHECK(pp_product(0xCF07) == Product::Mali450 && pp_product(0xCF08) == Product::Mali470 && pp_product(0) == Product::Unknown);
  CHECK(products_match(Model::Mali400, Product::Mali400, Product::Mali400) && products_match(Model::Mali400, Product::Mali300, Product::Mali300));
  CHECK(!products_match(Model::Mali400, Product::Mali450, Product::Mali450) && !products_match(Model::Mali400, Product::Mali200, Product::Mali200));
  CHECK(products_match(Model::Mali450, Product::Mali450, Product::Mali450) && !products_match(Model::Mali450, Product::Mali450, Product::Mali470));
  CHECK(products_match(Model::Mali470, Product::Unknown, Product::Mali470) && !products_match(Model::Mali470, Product::Mali400, Product::Mali470));
  CHECK(StringView(product_name(Product::Mali450)).equals("Mali-450") && StringView(model_name(Model::Mali470)).equals("Mali-470"));

  // 1.2: the generic compatible decides, a SoC one is enough on its own, unknown ones select nothing.
  CHECK(model_for_compatible_string("arm,mali-400").value_or(Model::Mali470) == Model::Mali400);
  CHECK(model_for_compatible_string("arm,mali-300").value_or(Model::Mali470) == Model::Mali400);
  CHECK(model_for_compatible_string("arm,mali400").value_or(Model::Mali470) == Model::Mali400);
  CHECK(model_for_compatible_string("arm,mali-470").value_or(Model::Mali400) == Model::Mali470);
  CHECK(model_for_compatible_string("amlogic,meson-gxl-mali").value_or(Model::Mali400) == Model::Mali450);
  CHECK(!model_for_compatible_string("arm,mali-t860") && !model_for_compatible_string(""));
  FakePlatformBus::Device node = FakePlatformBus::make("gpu@1c40000", "allwinner,sun7i-a20-mali");
  node.compatible[1].assign("arm,mali-400");
  node.compatible_count = 2;
  CHECK(model_for_compatible(node).value_or(Model::Mali450) == Model::Mali400);
  FakePlatformBus::Device h5 = FakePlatformBus::make("gpu@1e80000", "allwinner,sun50i-h5-mali");
  h5.compatible[1].assign("arm,mali-450");
  h5.compatible_count = 2;
  CHECK(model_for_compatible(h5).value_or(Model::Mali400) == Model::Mali450);
  CHECK(max_plb_blocks(h5, Model::Mali450) == 2048 && max_plb_blocks(node, Model::Mali400) == 512);
  FakePlatformBus::Device gxl = FakePlatformBus::make("gpu@d00c0000", "amlogic,meson-gxl-mali");
  CHECK(model_for_compatible(gxl).value_or(Model::Mali400) == Model::Mali450 && max_plb_blocks(gxl, Model::Mali450) == 4096);
  FakePlatformBus::Device other = FakePlatformBus::make("gpu@0", "vendor,other");
  CHECK(!model_for_compatible(other));
  CHECK(compatibles().size() == 29);
  for (const StringView c : compatibles()) CHECK(model_for_compatible_string(c).has_value());
}

void test_interrupt_names() {
  FakePlatformBus::Device d = FakePlatformBus::make("gpu", "arm,mali-450");
  FakePlatformBus::add_interrupt(d, "gp", 32);
  FakePlatformBus::add_interrupt(d, "gpmmu", 33);
  FakePlatformBus::add_interrupt(d, "pp", 34);
  FakePlatformBus::add_interrupt(d, "pp0", 35, false, false);
  FakePlatformBus::add_interrupt(d, "ppmmu0", 36);
  FakePlatformBus::add_interrupt(d, "pp7", 37);
  FakePlatformBus::add_interrupt(d, "pmu", 38);
  FakePlatformBus::add_interrupt(d, "ppmmu8", 39);   // no such unit: ignored
  InterruptMap map = InterruptMap::from(d);
  CHECK(map.gp.present && map.gp.number == 32 && map.gp_mmu.number == 33 && map.pp_broadcast.number == 34 && map.pmu.number == 38);
  CHECK(map.pp[0].present && map.pp[0].number == 35 && !map.pp[0].level && !map.pp[0].active_high);
  CHECK(map.pp_mmu[0].number == 36 && map.pp[7].number == 37 && !map.pp[1].present && !map.pp_mmu[7].present && !map.combined);

  FakePlatformBus::Device v = FakePlatformBus::make("gpu", "arm,mali400");
  FakePlatformBus::add_interrupt(v, "Mali_GP_IRQ", 40);
  FakePlatformBus::add_interrupt(v, "Mali_GP_MMU_IRQ", 41);
  FakePlatformBus::add_interrupt(v, "Mali_PP0_IRQ", 42);
  FakePlatformBus::add_interrupt(v, "Mali_PP0_MMU_IRQ", 43);
  FakePlatformBus::add_interrupt(v, "IRQPP5", 44);
  FakePlatformBus::add_interrupt(v, "IRQPPMMU5", 45);
  FakePlatformBus::add_interrupt(v, "IRQPP", 46);
  FakePlatformBus::add_interrupt(v, "IRQPMU", 47);
  map = InterruptMap::from(v);
  CHECK(map.gp.number == 40 && map.gp_mmu.number == 41 && map.pp[0].number == 42 && map.pp_mmu[0].number == 43);
  CHECK(map.pp[5].number == 44 && map.pp_mmu[5].number == 45 && map.pp_broadcast.number == 46 && map.pmu.number == 47);

  FakePlatformBus::Device c = FakePlatformBus::make("gpu", "stericsson,db8500-mali");
  FakePlatformBus::add_interrupt(c, "combined", 50);
  map = InterruptMap::from(c);
  CHECK(map.combined && map.gp.number == 50 && map.gp_mmu.number == 50 && map.pp[3].number == 50 && map.pp_mmu[3].number == 50 && !map.pmu.present);
}

InterruptMap lines_for(uint32_t pps, bool pmu) {
  InterruptMap map;
  map.gp.present = map.gp_mmu.present = map.pp_broadcast.present = true;
  for (uint32_t i = 0; i < kMaxPp; ++i)
    if (pps >> i & 1u) map.pp[i].present = map.pp_mmu[i].present = true;
  map.pmu.present = pmu;
  return map;
}

void test_discover() {
  {
    // Mali-400 MP2 without a PMU: PP0 and PP1; the interrupts of PP2/PP3 listed but no unit there (the MMU does not answer).
    FakeMaliUtgardGpu gpu(Model::Mali400, 0x3, false);
    Topology t;
    CHECK(discover(gpu, Model::Mali400, lines_for(0xF, false), &t) == DiscoverError::None);
    CHECK(t.pp_mask == 0x3 && t.pp_count == 2 && t.pp_mmu_mask == 0x3 && t.l2_mask == 0x1 && !t.has_pmu && !t.has_broadcast);
    CHECK(gpu.mmu(0).dte == 0 && gpu.mmu(1).dte == 0);   // the probe leaves DTE_ADDR 0
    // The probe of PP2/PP3's absent MMUs touches only their DTE_ADDR, which the model allows (7.2).
    CHECK(gpu.violations().empty());
  }
  {
    // Mali-450 MP6 with a PMU that has powered everything: PP4/PP5 use L2 cache 2.
    FakeMaliUtgardGpu gpu(Model::Mali450, 0x3F, true);
    gpu.set_pmu_off(0);
    Topology t;
    CHECK(discover(gpu, Model::Mali450, lines_for(0x3F, true), &t) == DiscoverError::None);
    CHECK(t.pp_mask == 0x3F && t.pp_count == 6 && t.l2_mask == 0x7 && t.has_pmu && t.has_broadcast);
    CHECK(gpu.violations().empty());
  }
  {
    // Mali-450 MP4 in a 0x17100 region: PP4-7 lie outside and are not touched; L2 cache 2 does not exist.
    FakeMaliUtgardGpu gpu(Model::Mali450, 0xF, false);
    Topology t;
    CHECK(discover(gpu, Model::Mali450, lines_for(0xFF, false), &t) == DiscoverError::None);
    CHECK(t.pp_mask == 0xF && t.l2_mask == 0x3 && gpu.violations().empty());
  }
  {
    // A PP whose interrupt is not listed is not used, even though its MMU answers.
    FakeMaliUtgardGpu gpu(Model::Mali400, 0xF, false);
    Topology t;
    CHECK(discover(gpu, Model::Mali400, lines_for(0xB, false), &t) == DiscoverError::None);
    CHECK(t.pp_mask == 0xB && t.pp_count == 3);
  }
  {
    FakeMaliUtgardGpu gpu(Model::Mali400, 0x1, false);
    Topology t;
    InterruptMap lines = lines_for(0x1, false);
    lines.gp_mmu.present = false;
    CHECK(discover(gpu, Model::Mali400, lines, &t) == DiscoverError::NoGpInterrupt);
    lines = lines_for(0x0, false);
    CHECK(discover(gpu, Model::Mali400, lines, &t) == DiscoverError::NoPp);
  }
  {
    // A powered-off GP MMU does not answer: the PMU must power up first.
    FakeMaliUtgardGpu gpu(Model::Mali400, 0x1, true);
    Topology t;
    CHECK(discover(gpu, Model::Mali400, lines_for(0x1, true), &t) == DiscoverError::NoGpMmu);
  }
  {
    // A Mali-450 described with a Mali-400-sized region.
    FakeMaliUtgardGpu gpu(Model::Mali400, 0x1, false);
    Topology t;
    CHECK(discover(gpu, Model::Mali450, lines_for(0x1, false), &t) == DiscoverError::RegionTooSmall);
    CHECK(gpu.access_count() == 0);
  }
  CHECK(StringView(discover_error_name(DiscoverError::NoPp)).equals("PP0 is not usable"));
}

}  // namespace

int main() {
  test_registers();
  test_layout();
  test_identification();
  test_interrupt_names();
  test_discover();
  if (g_failed) {
    printf("MaliUtgardLayoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliUtgardLayoutTest: all passed\n");
  return 0;
}
