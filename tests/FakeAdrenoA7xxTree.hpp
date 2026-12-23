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

// Host tests only: device trees shaped like the GPU part of an SM8550 board (A740, docs/Hardware/Qualcomm/AdrenoA7xx.md section 4.1: the
// windows, SPI 300 / 304 / 305, the GMU clocks and domains, the GPU SMMU with two GPU streams and GMU stream 5, the OPP tables, the zap
// carve-out, the AOSS QMP and the speed-bin fuse) and of a QCM2290 board (A702 with its GMU wrapper, AdrenoA6xx.md). Addresses and SPI numbers
// are the document's; the clock, power-domain and interconnect cells are placeholders of this test tree. Every piece can be left out or broken
// through TreeOptions for the failure paths.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "FdtBuilder.hpp"

namespace drivertest {

struct AdrenoA7xxTreeOptions {
  bool a702 = false;                 // QCM2290: wrapper node, GPU-node clocks, no rscc / pdc / hfi / gmu lines
  std::string gpu_compatible = "qcom,adreno-43050a01";
  bool cx_mem = true, cx_dbgc = true;
  bool gmu_phandle = true;
  bool gmu_disabled = false;
  bool gmu_wrong_kind = false;       // a740 tree pointing at a wrapper, or a702 at a full GMU
  bool rscc = true, pdc = true;
  bool gpu_irq = true, hfi_irq = true, gmu_irq = true;
  bool cx_domain = true, gx_domain = true, gmu_clock = true, hub_clock = true;
  bool gpu_iommu = true, gmu_iommu = true;
  uint32_t iommu_cells = 2;
  bool gpu_opps = true, gmu_opps = true;
  bool opp_without_level = false;
  bool opp_hz_bad = false;
  bool all_opps_disabled = false;
  bool acd = true;
  uint32_t extra_opps = 0;           // more points than the table holds
  bool zap = true, zap_firmware_name = true, zap_region = true;
  bool zap_region_dangling = false;
  bool qmp = true;
  bool speed_bin = true;
  uint32_t speed_bin_bits = 8;       // the `bits` cell's width (offset 5)
  bool prr_smmu = true;              // the SMMU node lists qcom,smmu-500 and qcom,adreno-smmu
};

struct AdrenoA7xxTree {
  static constexpr uint32_t kGic = 1, kGmu = 2, kSmmu = 3, kGpuOpp = 4, kGmuOpp = 5, kZapMem = 6, kQmp = 7, kSpeedBin = 8, kGpuCc = 9,
                            kRpmhpd = 10, kNoc = 11;
  static constexpr uint64_t kGpuBase = 0x03d00000, kCxMem = 0x03d9e000, kCxDbgc = 0x03d61000, kGmuBase = 0x03d6a000, kRscc = 0x03d50000,
                            kPdc = 0x0b280000, kZapBase = 0x8a000000, kQfprom = 0x221c8000;
  static constexpr uint32_t kGpuSpi = 300, kHfiSpi = 304, kGmuSpi = 305;
  static constexpr uint32_t kSpeedBinOffset = 0x119;
  static constexpr uint32_t kOppCount = 6;

  static std::vector<uint8_t> build(const AdrenoA7xxTreeOptions& o = {}) {
    FdtBuilder t;
    t.begin_node("");
    t.prop_strings("compatible", {"qcom,sm8550-mtp", "qcom,sm8550"});
    t.prop_u32("#address-cells", 2).prop_u32("#size-cells", 2).prop_phandle("interrupt-parent", kGic);

    t.begin_node("reserved-memory");
    t.prop_u32("#address-cells", 2).prop_u32("#size-cells", 2).prop_empty("ranges");
    t.begin_node("gpu-microcode@8a000000");
    t.prop_cells("reg", {0, static_cast<uint32_t>(kZapBase), 0, 0x2000}).prop_empty("no-map").prop_u32("phandle", kZapMem);
    t.end_node();
    t.end_node();

    t.begin_node("soc@0");
    t.prop_string("compatible", "simple-bus").prop_u32("#address-cells", 2).prop_u32("#size-cells", 2).prop_empty("ranges");

    t.begin_node("interrupt-controller@17100000");
    t.prop_string("compatible", "arm,gic-v3").prop_cells("reg", {0, 0x17100000, 0, 0x10000});
    t.prop_empty("interrupt-controller").prop_u32("#interrupt-cells", 3).prop_u32("phandle", kGic);
    t.end_node();

    t.begin_node("clock-controller@3d90000");
    t.prop_string("compatible", "qcom,sm8550-gpucc").prop_cells("reg", {0, 0x3d90000, 0, 0xa000});
    t.prop_u32("#clock-cells", 1).prop_u32("#power-domain-cells", 1).prop_u32("phandle", kGpuCc);
    t.end_node();
    t.begin_node("power-controller");
    t.prop_string("compatible", "qcom,sm8550-rpmhpd").prop_u32("#power-domain-cells", 1).prop_u32("phandle", kRpmhpd);
    t.end_node();
    t.begin_node("interconnect@9100000");
    t.prop_string("compatible", "qcom,sm8550-gem-noc").prop_cells("reg", {0, 0x9100000, 0, 0xbd080});
    t.prop_u32("#interconnect-cells", 2).prop_u32("phandle", kNoc);
    t.end_node();

    t.begin_node("efuse@221c8000");
    t.prop_string("compatible", "qcom,sm8550-qfprom").prop_cells("reg", {0, static_cast<uint32_t>(kQfprom), 0, 0x1000});
    t.prop_u32("#address-cells", 1).prop_u32("#size-cells", 1);
    t.begin_node("gpu-speed-bin@119");
    t.prop_cells("reg", {kSpeedBinOffset, 2}).prop_cells("bits", {5, o.speed_bin_bits}).prop_u32("phandle", kSpeedBin);
    t.end_node();
    t.end_node();

    t.begin_node("power-management@c300000");
    t.prop_string("compatible", "qcom,sm8550-aoss-qmp").prop_cells("reg", {0, 0xc300000, 0, 0x400}).prop_u32("phandle", kQmp);
    t.end_node();

    const bool wrapper = o.a702 != o.gmu_wrong_kind;

    // The GPU node.
    t.begin_node(o.a702 ? "gpu@5900000" : "gpu@3d00000");
    t.prop_strings("compatible", {o.gpu_compatible, "qcom,adreno"});
    {
      std::vector<uint32_t> reg;
      std::vector<std::string> names;
      const uint32_t base = static_cast<uint32_t>(o.a702 ? 0x05900000 : kGpuBase);
      reg.insert(reg.end(), {0, base, 0, 0x40000});
      names.push_back("kgsl_3d0_reg_memory");
      if (o.cx_mem) {
        reg.insert(reg.end(), {0, static_cast<uint32_t>(kCxMem), 0, 0x1000});
        names.push_back("cx_mem");
      }
      if (o.cx_dbgc) {
        reg.insert(reg.end(), {0, static_cast<uint32_t>(kCxDbgc), 0, 0x800});
        names.push_back("cx_dbgc");
      }
      t.prop_cells("reg", reg).prop_strings("reg-names", names);
    }
    if (o.gpu_irq) t.prop_cells("interrupts", {0, kGpuSpi, 4});
    if (o.gpu_iommu) {
      if (o.iommu_cells == 2) t.prop_cells("iommus", {kSmmu, 0, 0, kSmmu, 1, 0});
      else t.prop_cells("iommus", {kSmmu, 0});
    }
    if (o.gmu_phandle) t.prop_phandle("qcom,gmu", kGmu);
    if (o.gpu_opps) t.prop_phandle("operating-points-v2", kGpuOpp);
    t.prop_cells("interconnects", {kNoc, 1, kNoc, 2}).prop_string("interconnect-names", "gfx-mem");
    if (o.a702) {
      t.prop_cells("clocks", {kGpuCc, 1, kGpuCc, 2, kGpuCc, 3}).prop_strings("clock-names", {"core", "iface", "mem_iface"});
    }
    if (o.speed_bin) t.prop_phandle("nvmem-cells", kSpeedBin).prop_string("nvmem-cell-names", "speed_bin");
    if (o.zap) {
      t.begin_node("zap-shader");
      if (o.zap_region) t.prop_phandle("memory-region", o.zap_region_dangling ? 99 : kZapMem);
      if (o.zap_firmware_name) t.prop_string("firmware-name", "qcom/sm8550/a740_zap.mbn");
      t.end_node();
    }
    t.begin_node("opp-table");
    t.prop_string("compatible", "operating-points-v2").prop_u32("phandle", kGpuOpp);
    static constexpr uint32_t kHz[kOppCount] = {220000000, 285000000, 348000000, 401000000, 487000000, 680000000};
    static constexpr uint32_t kLevel[kOppCount] = {48, 56, 64, 80, 128, 256};
    static constexpr uint32_t kKbps[kOppCount] = {2136719, 3972656, 5285156, 6074219, 8171875, 16500000};
    for (uint32_t i = 0; i < kOppCount + o.extra_opps; ++i) {
      const uint32_t n = i < kOppCount ? i : kOppCount - 1;
      const uint64_t hz = uint64_t{kHz[n]} + (i < kOppCount ? 0 : 1000 * (i - kOppCount + 1));
      t.begin_node("opp-" + std::to_string(hz));
      if (o.opp_hz_bad && i == 2) t.prop_cells("opp-hz", {1, 2, 3});
      else t.prop_u64("opp-hz", hz);
      if (!(o.opp_without_level && i == 1)) t.prop_u32("opp-level", kLevel[n]);
      t.prop_cells("opp-peak-kBps", {kKbps[n]});
      if (o.acd) t.prop_u32("qcom,opp-acd-level", 0xc0285ffd + i);
      t.prop_u32("opp-supported-hw", i == kOppCount - 1 ? 0x2 : 0x3);
      if (o.all_opps_disabled || i == 3) t.prop_string("status", "disabled");   // point 3 is always disabled: it must be skipped
      t.end_node();
    }
    t.end_node();   // opp-table
    t.end_node();   // gpu

    // The GMU (or wrapper) node.
    t.begin_node(wrapper ? "gmu@596a000" : "gmu@3d6a000");
    if (wrapper) t.prop_string("compatible", "qcom,adreno-gmu-wrapper");
    else t.prop_strings("compatible", {"qcom,adreno-gmu-740.1", "qcom,adreno-gmu"});
    if (o.gmu_disabled) t.prop_string("status", "disabled");
    {
      std::vector<uint32_t> reg = {0, static_cast<uint32_t>(wrapper ? 0x0596a000 : kGmuBase), 0, wrapper ? 0x30000u : 0x35000u};
      std::vector<std::string> names = {"gmu"};
      if (!wrapper && o.rscc) {
        reg.insert(reg.end(), {0, static_cast<uint32_t>(kRscc), 0, 0x10000});
        names.push_back("rscc");
      }
      if (!wrapper && o.pdc) {
        reg.insert(reg.end(), {0, static_cast<uint32_t>(kPdc), 0, 0x10000});
        names.push_back("gmu_pdc");
      }
      t.prop_cells("reg", reg).prop_strings("reg-names", names);
    }
    if (!wrapper) {
      std::vector<uint32_t> irqs;
      std::vector<std::string> names;
      if (o.hfi_irq) { irqs.insert(irqs.end(), {0, kHfiSpi, 4}); names.push_back("hfi"); }
      if (o.gmu_irq) { irqs.insert(irqs.end(), {0, kGmuSpi, 4}); names.push_back("gmu"); }
      if (!irqs.empty()) t.prop_cells("interrupts", irqs).prop_strings("interrupt-names", names);
      std::vector<uint32_t> clocks;
      std::vector<std::string> clock_names;
      const char* all[] = {"ahb", "gmu", "cxo", "axi", "memnoc", "hub", "demet"};
      uint32_t id = 10;
      for (const char* name : all) {
        if ((!o.gmu_clock && std::string(name) == "gmu") || (!o.hub_clock && std::string(name) == "hub")) continue;
        clocks.insert(clocks.end(), {kGpuCc, id++});
        clock_names.push_back(name);
      }
      t.prop_cells("clocks", clocks).prop_strings("clock-names", clock_names);
      if (o.gmu_iommu) t.prop_cells("iommus", {kSmmu, 5, 0});
      if (o.gmu_opps) t.prop_phandle("operating-points-v2", kGmuOpp);
      if (o.qmp) t.prop_phandle("qcom,qmp", kQmp);
    }
    {
      std::vector<uint32_t> domains;
      std::vector<std::string> names;
      if (o.cx_domain) { domains.insert(domains.end(), {kGpuCc, 0}); names.push_back("cx"); }
      if (o.gx_domain) { domains.insert(domains.end(), {kGpuCc, 1}); names.push_back("gx"); }
      if (!domains.empty()) t.prop_cells("power-domains", domains).prop_strings("power-domain-names", names);
    }
    t.prop_u32("phandle", kGmu);
    if (!wrapper) {
      t.begin_node("opp-table");
      t.prop_string("compatible", "operating-points-v2").prop_u32("phandle", kGmuOpp);
      t.begin_node("opp-200000000");
      t.prop_u64("opp-hz", 200000000).prop_u32("opp-level", 48);
      t.end_node();
      t.begin_node("opp-500000000");
      t.prop_u64("opp-hz", 500000000).prop_u32("opp-level", 64);
      t.end_node();
      t.end_node();
    }
    t.end_node();   // gmu

    t.begin_node("iommu@3da0000");
    if (o.prr_smmu) t.prop_strings("compatible", {"qcom,sm8550-smmu-500", "qcom,adreno-smmu", "qcom,smmu-500", "arm,mmu-500"});
    else t.prop_strings("compatible", {"qcom,sm8250-smmu-500", "qcom,adreno-smmu", "qcom,smmu-500", "arm,mmu-500"});
    t.prop_cells("reg", {0, 0x3da0000, 0, 0x40000}).prop_u32("#iommu-cells", 2).prop_u32("phandle", kSmmu);
    t.end_node();

    t.end_node();   // soc
    t.end_node();   // root
    return t.finish();
  }
};

}  // namespace drivertest
