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

// A devicetree with the AGX GPU node's power properties (docs/Hardware/Apple/Agx.md 15.2) and its performance-state tables, as m1n1 writes
// them, with switches to leave out or cut a property. Shared by the AGX tests that need a power configuration.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <functional>
#include <string>
#include <vector>
#include "FdtBuilder.hpp"
#include "Hardware/Driver/Fdt.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxChip.hpp"

namespace drivertest {

inline uint32_t agx_float_bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

// What the tree is built with, and what to break.
struct TreeOptions {
  uint32_t clusters = 1, dies = 1;
  bool csafr = false;
  std::string omit;              // a property of the GPU node to leave out
  std::string truncate;          // a GPU-node property to cut by one cell
  uint32_t states = 3;
  uint32_t voltages = 0;         // opp-microvolt values per state (0: one per cluster)
  std::vector<uint32_t> zones = {5000, 1000, 50, 6000, 500, 40};
  // For a whole board: the GPU node's name, more nodes at the root (before the GPU node) and more properties of the GPU node.
  std::string gpu_name = "gpu";
  std::function<void(FdtBuilder&)> root_nodes;
  std::function<void(FdtBuilder&)> gpu_properties;
};

inline constexpr uint32_t kOppPhandle = 10, kCsPhandle = 11, kAfrPhandle = 12;

inline void add_scalar(FdtBuilder& t, const TreeOptions& o, const std::string& name, std::vector<uint32_t> cells) {
  if (o.omit == name) return;
  if (o.truncate == name) cells.pop_back();
  t.prop_cells(name, cells);
}

inline std::vector<uint8_t> make_tree(const TreeOptions& o) {
  FdtBuilder t;
  t.begin_node("");
  t.prop_u32("#address-cells", 2).prop_u32("#size-cells", 2);
  auto table = [&](const char* name, uint32_t phandle, uint32_t states, uint32_t voltages, bool power) {
    t.begin_node(name);
    t.prop_u32("phandle", phandle);
    for (uint32_t i = 0; i < states; ++i) {
      t.begin_node("opp" + std::to_string(i));
      t.prop_u64("opp-hz", 396000000ull + 300000000ull * i);
      std::vector<uint32_t> microvolts;
      for (uint32_t v = 0; v < voltages; ++v) microvolts.push_back(400000 + 100000 * i + 1000 * v);
      t.prop_cells("opp-microvolt", microvolts);
      if (power) t.prop_u32("opp-microwatt", 1000000 + 2000000 * i);
      t.end_node();
    }
    t.end_node();
  };
  table("opp-table", kOppPhandle, o.states, o.voltages ? o.voltages : o.clusters, true);
  if (o.csafr) {
    table("cs-opp", kCsPhandle, 4, o.dies, false);
    table("afr-opp", kAfrPhandle, 3, o.dies, false);
  }
  if (o.root_nodes) o.root_nodes(t);
  t.begin_node(o.gpu_name);
  if (o.gpu_properties) o.gpu_properties(t);
  add_scalar(t, o, "operating-points-v2", {kOppPhandle});
  if (o.csafr) {
    add_scalar(t, o, "apple,cs-opp", {kCsPhandle});
    add_scalar(t, o, "apple,afr-opp", {kAfrPhandle});
    std::vector<uint32_t> cs, afr;
    for (uint32_t d = 0; d < o.dies; ++d) {
      cs.push_back(agx_float_bits(1.5f + d));
      afr.push_back(agx_float_bits(3.5f + d));
    }
    add_scalar(t, o, "apple,cs-leak-coef", cs);
    add_scalar(t, o, "apple,afr-leak-coef", afr);
    add_scalar(t, o, "apple,csafr-min-sram-microvolt", {790000});
  }
  if (!o.zones.empty()) add_scalar(t, o, "apple,power-zones", o.zones);
  std::vector<uint32_t> core, sram;
  for (uint32_t c = 0; c < o.clusters; ++c) {
    core.push_back(agx_float_bits(6.0f + c));
    sram.push_back(agx_float_bits(0.5f + c));
  }
  add_scalar(t, o, "apple,core-leak-coef", core);
  add_scalar(t, o, "apple,sram-leak-coef", sram);
  add_scalar(t, o, "apple,power-sample-period", {8});
  add_scalar(t, o, "apple,min-sram-microvolt", {850000});
  add_scalar(t, o, "apple,avg-power-filter-tc-ms", {1000});
  add_scalar(t, o, "apple,avg-power-ki-only", {agx_float_bits(0.6375f)});
  add_scalar(t, o, "apple,avg-power-kp", {agx_float_bits(0.58f)});
  add_scalar(t, o, "apple,avg-power-min-duty-cycle", {40});
  add_scalar(t, o, "apple,avg-power-target-filter-tc", {125});
  add_scalar(t, o, "apple,fast-die0-integral-gain", {agx_float_bits(500.0f)});
  add_scalar(t, o, "apple,fast-die0-proportional-gain", {agx_float_bits(72.0f)});
  add_scalar(t, o, "apple,perf-filter-drop-threshold", {0});
  add_scalar(t, o, "apple,perf-filter-time-constant", {5});
  add_scalar(t, o, "apple,perf-filter-time-constant2", {50});
  add_scalar(t, o, "apple,perf-integral-gain2", {agx_float_bits(0.197392f)});
  add_scalar(t, o, "apple,perf-integral-min-clamp", {0});
  add_scalar(t, o, "apple,perf-proportional-gain2", {agx_float_bits(6.853981f)});
  add_scalar(t, o, "apple,perf-tgt-utilization", {85});
  add_scalar(t, o, "apple,ppm-filter-time-constant-ms", {100});
  add_scalar(t, o, "apple,ppm-ki", {agx_float_bits(91.5f)});
  add_scalar(t, o, "apple,ppm-kp", {agx_float_bits(6.9f)});
  add_scalar(t, o, "apple,pwr-min-duty-cycle", {40});
  add_scalar(t, o, "apple,idle-off-delay-ms", {3});   // overrides the default 2
  t.end_node();
  t.end_node();
  return t.finish();
}

struct Tree {
  std::vector<uint8_t> blob;
  hardware::driver::FdtReader reader;
  hardware::driver::FdtNode gpu;
  explicit Tree(const TreeOptions& o) : blob(make_tree(o)) {
    if (!reader.open(ConstByteView(blob.data(), blob.size()))) abort();
    gpu = reader.find_path(("/" + o.gpu_name).c_str());
  }
};

inline TreeOptions options_for(hardware::agx::Soc soc) {
  const hardware::agx::ChipConfig& chip = hardware::agx::chip_config(soc);
  TreeOptions o;
  o.clusters = chip.max_num_clusters;
  o.dies = chip.num_dies;
  o.csafr = chip.has_csafr;
  return o;
}

}  // namespace drivertest
