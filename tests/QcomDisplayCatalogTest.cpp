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

// The generated DPU catalog against values read from docs/Hardware/Qualcomm/DisplayMdpDpu.Catalog.md, and its internal consistency
// (every reference between blocks resolves, ids are unique, interrupts lie in registers the layout has).
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayInterrupts.hpp"

using namespace hardware::qcom_display;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static void test_lookup() {
  CHECK(catalogs().size() == 34);
  const Catalog* sdm845 = find_catalog(4, 0);
  CHECK(sdm845 != nullptr);
  if (sdm845 == nullptr) return;
  CHECK(find_catalog_by_soc("sdm845") == sdm845);
  CHECK(find_catalog_by_soc("SDM845") == sdm845);
  CHECK(find_catalog_by_soc("sdm84") == nullptr);
  CHECK(find_catalog_by_soc("") == nullptr);
  CHECK(find_catalog(4, 9) == nullptr);
  CHECK(find_catalog(0, 0) == nullptr);
  CHECK(find_catalog(13, 0) != nullptr && find_catalog_by_soc("kaanapali") == find_catalog(13, 0));
  CHECK(find_catalog(1, 14) != nullptr && find_catalog(1, 14)->major == 1 && find_catalog(1, 14)->minor == 14);
  // Ascending order, no version twice.
  for (uint64_t i = 1; i < catalogs().size(); ++i) {
    const Catalog& a = catalogs()[i - 1];
    const Catalog& b = catalogs()[i];
    CHECK((a.major < b.major) || (a.major == b.major && a.minor < b.minor));
  }
}

static void test_sdm845_values() {
  const Catalog& c = *find_catalog(4, 0);
  CHECK(c.caps->max_mixer_width == 2560 && c.caps->max_mixer_blendstages == 11 && c.caps->has_src_split && c.caps->has_3d_merge);
  CHECK(c.caps->pixel_ram_size == 50 * 1024);
  CHECK(c.mdp->len == 0x45c && c.mdp->clock_controls.size() == 8);
  CHECK(c.ctl.size() == 5 && c.ctl[0].base == 0x1000 && c.ctl[4].base == 0x1800);
  CHECK((c.ctl[0].features & feature::kCtlSplitDisplay) && !(c.ctl[2].features & feature::kCtlSplitDisplay));
  CHECK(c.ctl[0].irq_start == irq_index(IrqRegister::Top0Intr2, 9) && c.ctl[4].irq_start == irq_index(IrqRegister::Top0Intr2, 13));
  const SsppConfig* vig0 = c.find_sspp(SsppId::Vig0);
  CHECK(vig0 != nullptr && vig0->base == 0x4000 && vig0->len == 0x1c8 && vig0->type == SsppType::Vig && vig0->xin_id == 0);
  CHECK(vig0 && vig0->scaler == ScalerKind::Qseed3 && vig0->scaler_version == ((1u << 16) | 3) && vig0->scaler_base == 0xa00 && vig0->csc_base == 0x1a00);
  CHECK(vig0 && (vig0->features & feature::kSsppSmartDmaV2) && (vig0->features & feature::kSsppCsc10Bit) && !(vig0->features & feature::kSsppCursor));
  CHECK(vig0 && vig0->clock.reg == 0x2ac && vig0->clock.bit == 0);
  const SsppConfig* dma2 = c.find_sspp(SsppId::Dma2);
  CHECK(dma2 != nullptr && dma2->base == 0x28000 && dma2->type == SsppType::Dma && (dma2->features & feature::kSsppCursor) && dma2->xin_id == 9);
  CHECK(dma2 && dma2->scaler == ScalerKind::None && dma2->csc_base == 0 && dma2->clock.reg == 0x2bc && dma2->clock.bit == 8);
  CHECK(c.find_sspp(SsppId::Rgb0) == nullptr && c.find_sspp(SsppId::Dma4) == nullptr);
  CHECK(c.lm.size() == 4 && c.find_lm(3) == nullptr);
  const LmConfig* lm5 = c.find_lm(5);
  CHECK(lm5 != nullptr && lm5->base == 0x49000 && lm5->pair == 2 && lm5->pingpong == 3 && lm5->dspp == 3 && lm5->stage_count == 11);
  CHECK(lm5 && (lm5->features & feature::kMixerSourceSplit));
  CHECK(c.dspp.size() == 4 && c.find_dspp(2)->base == 0x58000);
  const PingpongConfig* pp2 = c.find_pingpong(2);
  CHECK(pp2 != nullptr && pp2->base == 0x71000 && pp2->irq_done == irq_index(IrqRegister::Top0, 10) && pp2->irq_rdptr == irq_index(IrqRegister::Top0, 14));
  CHECK(pp2 && pp2->merge_3d == kNoBlock);
  CHECK(c.dsc.size() == 4 && c.find_dsc(3)->base == 0x80c00 && c.find_dsc(3)->enc_len == 0);
  CHECK(c.intf.size() == 4);
  const IntfConfig* intf1 = c.find_intf(1);
  CHECK(intf1 != nullptr && intf1->type == IntfType::Dsi && intf1->controller == 0 && intf1->prog_fetch_lines_worst_case == 24);
  CHECK(intf1 && intf1->irq_underrun == irq_index(IrqRegister::Top0, 26) && intf1->irq_vsync == irq_index(IrqRegister::Top0, 27) && intf1->irq_tear_rdptr == 0);
  CHECK(c.find_intf_for(IntfType::Dsi, 1) == c.find_intf(2));
  CHECK(c.find_intf_for(IntfType::Dp, 0) == c.find_intf(0));
  CHECK(c.find_intf_for(IntfType::Hdmi, 0) == nullptr);
  // The HDMI INTF (no controller index in the catalog) is found by type alone on the SoCs that have one.
  const Catalog* m8998 = find_catalog_by_soc("msm8998");
  CHECK(m8998 && m8998->find_intf_for(IntfType::Hdmi, kNoController) == m8998->find_intf(3) && m8998->find_intf_for(IntfType::Hdmi, 0) == m8998->find_intf(3));
  CHECK(c.find_intf_for(IntfType::Dsi, kNoController) == nullptr);
  CHECK(c.wb.size() == 0 && c.merge_3d.size() == 0 && c.cwb.size() == 0);
  CHECK(c.cdm.base == 0x79200 && c.cdm.len == 0x224);
  CHECK(c.perf->max_bw_low == 6800000 && c.perf->min_core_ib == 2400000);
  CHECK(c.vbif != nullptr && c.vbif->qos_rt.size() > 0);
  CHECK(StringView(c.soc).equals("SDM845"));
}

static void test_version_gates() {
  const Catalog& sdm845 = *find_catalog(4, 0);
  const Catalog& sm8550 = *find_catalog(9, 0);
  const Catalog& kaanapali = *find_catalog(13, 0);
  const Catalog& msm8996 = *find_catalog(1, 7);
  CHECK(!msm8996.lm_const_alpha() && sdm845.lm_const_alpha());
  CHECK(sdm845.hdmi_dp_core_select() && !sm8550.hdmi_dp_core_select());
  CHECK(!sdm845.ctl_v1() && sm8550.ctl_v1() && find_catalog(5, 0)->ctl_v1());
  CHECK(!sdm845.fetch_pipe_active() && sm8550.fetch_pipe_active());
  CHECK(sm8550.per_pipe_clock() && sm8550.layer_ext4() && !find_catalog(8, 1)->layer_ext4());
  CHECK(!sm8550.lm_source_select() && find_catalog(12, 0)->lm_source_select());
  CHECK(kaanapali.sspp_v13() && !find_catalog(12, 4)->sspp_v13());
  CHECK(sm8550.at_least(9) && sm8550.at_least(9, 0) && !sm8550.at_least(9, 1) && sm8550.at_least(8, 7));
  // DPU 9 has no clock-force bits per pipe; DPU 13 has the split SSPP layout.
  CHECK(sm8550.find_sspp(SsppId::Vig0)->clock.reg == 0);
  const SsppConfig* k_vig0 = kaanapali.find_sspp(SsppId::Vig0);
  CHECK(k_vig0 != nullptr && k_vig0->rec0_rec1 && k_vig0->scaler_base == 0x2000 && k_vig0->scaler_len == 0xec && k_vig0->csc_base == 0x1800);
  CHECK(kaanapali.cdm.base == 0x19e000);
  const IntfConfig* k_intf1 = kaanapali.find_intf(1);
  CHECK(k_intf1 != nullptr && k_intf1->base == 0x18e000 && k_intf1->irq_tear_rdptr == irq_index(IrqRegister::Intf1Tear, 2));
}

// Every catalog: ids unique, references resolve, interrupts lie in registers that the interrupt layout of the version has.
static void test_consistency() {
  for (const Catalog& c : catalogs()) {
    CHECK(c.caps != nullptr && c.mdp != nullptr && c.vbif != nullptr && c.perf != nullptr);
    CHECK(c.ctl.size() > 0 && c.sspp.size() > 0 && c.lm.size() > 0 && c.pingpong.size() > 0 && c.intf.size() > 0);
    for (const LmConfig& lm : c.lm) {
      CHECK(c.find_lm(lm.id) == &lm);
      CHECK(lm.pair == kNoBlock || (c.find_lm(lm.pair) != nullptr && c.find_lm(lm.pair)->pair == lm.id));
      CHECK(c.find_pingpong(lm.pingpong) != nullptr);
      CHECK(lm.dspp == kNoBlock || c.find_dspp(lm.dspp) != nullptr);
      CHECK(lm.stage_count > 0 && lm.stage_count <= kMaxBlendStages);
    }
    for (const SsppConfig& pipe : c.sspp) {
      CHECK(c.find_sspp(pipe.id) == &pipe);
      CHECK(pipe.base + pipe.len > pipe.base);
      CHECK((pipe.scaler == ScalerKind::None) == (pipe.scaler_len == 0));
      // Below DPU 9 every pipe of a catalog with clock controls has its clock-force bit.
      if (!c.per_pipe_clock() && c.mdp->clock_controls.size() > 0) CHECK(pipe.clock.reg != 0);
    }
    for (const PingpongConfig& pp : c.pingpong) {
      CHECK(c.find_pingpong(pp.id) == &pp);
      // The one dangling reference of the companion (status file, open gaps): Glymur's PINGPONG_CWB_0/1 name MERGE_3D_4, which its
      // merge_3d table does not list. find_merge_3d() answers null for it, which callers handle like any missing block.
      const bool known_dangling = c.major == 12 && c.minor == 2 && pp.id >= kPingpongCwbFirst && pp.merge_3d == 4;
      CHECK(known_dangling == (pp.merge_3d != kNoBlock && c.find_merge_3d(pp.merge_3d) == nullptr));
    }
    for (const IntfConfig& intf : c.intf) CHECK(c.find_intf(intf.id) == &intf);
    for (const CtlConfig& ctl : c.ctl) CHECK(c.find_ctl(ctl.id) == &ctl);
    for (const DsppConfig& dspp : c.dspp) CHECK(c.find_dspp(dspp.id) == &dspp);
    for (const DscConfig& dsc : c.dsc) CHECK(c.find_dsc(dsc.id) == &dsc && (c.dsc_1_2() ? dsc.enc_len != 0 : true));
    for (const WbConfig& wb : c.wb) CHECK(c.find_wb(wb.id) == &wb && wb.irq_done != 0);

    // Interrupts: every one the catalog names is in a register of the version's layout, and DpuInterrupts treats it as present.
    struct Probe final : hardware::driver::IRegisterSpace {
      uint64_t read(uint64_t, uint8_t) override { return 0; }
      void write(uint64_t, uint8_t, uint64_t) override {}
      uint64_t length() const override { return 0x200000; }
    } probe;
    DpuInterrupts irqs(probe, c);
    auto in_layout = [&](IrqIndex irq) {
      if (irq == 0) return true;
      return ((irqs.present_mask() >> irq_register(irq)) & 1) != 0;
    };
    for (const PingpongConfig& pp : c.pingpong) CHECK(in_layout(pp.irq_done) && in_layout(pp.irq_rdptr));
    for (const IntfConfig& intf : c.intf) CHECK(in_layout(intf.irq_underrun) && in_layout(intf.irq_vsync) && in_layout(intf.irq_tear_rdptr));
    for (const CtlConfig& ctl : c.ctl) CHECK(in_layout(ctl.irq_start));
    for (const WbConfig& wb : c.wb) CHECK(in_layout(wb.irq_done));
  }
}

static void test_generated_registers() {
  // A few constants of the DpuRegisters companion, as the main document gives them (5.4).
  CHECK(dpu_reg::ctl::kCtlTop == 0x014);
  CHECK(dpu_reg::ctl::kCtlFlush == 0x018);
  CHECK(dpu_reg::ctl::kCtlSwReset == 0x030);
  CHECK(dpu_reg::ctl::kCtlFetchPipeActive == 0x0fc);
}

int main() {
  test_lookup();
  test_sdm845_values();
  test_version_gates();
  test_consistency();
  test_generated_registers();
  if (g_failed) {
    printf("QcomDisplayCatalogTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("QcomDisplayCatalogTest: all passed\n");
  return 0;
}
