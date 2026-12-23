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

// The i915 facts of docs/Hardware/Intel/Gen12XeLP.md section 17 (topology, engines with their capabilities, memory regions, GuC/HuC/PXP),
// checked through the wave 1 GETPARAM answers user space sees.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpI915.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::I915DeviceFacts;
using hardware::intel_mem::IntelMemCaller;
using hardware::intel_mem::MemStatus;
namespace u = hardware::intel_mem::uapi_i915;

static int g_failed = 0;
#define CHECK(cond)                                                             \
  do {                                                                          \
    if (!(cond)) {                                                              \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                               \
    }                                                                           \
  } while (0)

static XeLpIdentity id_for(uint16_t device, uint8_t revision = 0) {
  XeLpIdentity id;
  CHECK(identify(kIntelVendor, device, revision, &id));
  return id;
}

static int32_t param(const I915DeviceFacts& f, uint32_t p, int32_t* v) {
  return hardware::intel_mem::i915_getparam_value(f, IntelMemCaller{}, static_cast<int32_t>(p), v);
}

static XeLpTopology tgl_topology() {
  XeLpTopology t;
  t.slice_mask = 1;
  t.dss_mask = 0x3d;      // DSS 1 fused off: 5 DSS
  t.eu_mask = 0xfff;      // 12 EUs per DSS
  t.eus_per_dss = 12;
  t.video = 0x5;          // VCS0, VCS2
  t.video_enhance = 0x1;
  t.video_sfc = 0x1;      // only VCS0 (its pair's even box)
  t.video_enhance_sfc = 0x1;
  return t;
}

static XeLpI915Inputs inputs() {
  XeLpI915Inputs in;
  in.engines_started = kStartedRcs0 | kStartedBcs0 | kStartedVcs0 | kStartedVcs2 | kStartedVecs0;
  in.cs_timestamp_hz = 19'200'000;
  in.system_memory_bytes = uint64_t{8} << 30;
  in.system_memory_free = uint64_t{6} << 30;
  in.stolen_bytes = 64u << 20;
  return in;
}

static void test_tiger_lake() {
  const XeLpIdentity id = id_for(0x9a49);
  I915DeviceFacts f;
  CHECK(make_xelp_i915_facts(id, tgl_topology(), inputs(), &f) == MemStatus::Ok);
  int32_t v = 0;
  CHECK(param(f, u::kI915ParamChipsetId, &v) == 0 && v == 0x9a49);
  CHECK(param(f, u::kI915ParamSubsliceTotal, &v) == 0 && v == 5);
  CHECK(param(f, u::kI915ParamEuTotal, &v) == 0 && v == 60);
  CHECK(param(f, u::kI915ParamHasBsd, &v) == 0 && v == 1 && param(f, u::kI915ParamHasBsd2, &v) == 0 && v == 1);
  CHECK(param(f, u::kI915ParamHasVebox, &v) == 0 && v == 1 && param(f, u::kI915ParamHasBlt, &v) == 0 && v == 1);
  CHECK(param(f, u::kI915ParamHucStatus, &v) == -hardware::intel_mem::err::kNoDev);
  CHECK(f.topology.max_slices == 1 && f.topology.max_subslices == 6 && f.topology.max_eus_per_subslice == 16);
  CHECK(f.topology.subslice_mask[0] == 0x3d && f.topology.eu_mask[2] == 0xfff && f.topology.eu_mask[1] == 0);
  CHECK(f.engine_count == 5 && f.cs_timestamp_hz == 19'200'000 && !f.guc_submission);
  // Video: VCS0 uabi 0 with HEVC and SFC, VCS2 uabi 1 (logical 1) with HEVC only; VECS0 with SFC.
  const auto* vcs0 = f.find_engine(2, 0);
  const auto* vcs2 = f.find_engine(2, 1);
  const auto* vecs = f.find_engine(3, 0);
  CHECK(vcs0 && vcs0->capabilities == (u::kI915VideoClassCapabilityHevc | u::kI915VideoAndEnhanceClassCapabilitySfc));
  CHECK(vcs2 && vcs2->capabilities == u::kI915VideoClassCapabilityHevc && vcs2->logical_instance == 1);
  CHECK(vecs && vecs->capabilities == u::kI915VideoAndEnhanceClassCapabilitySfc && vecs->has_context_image);
  // Regions: system memory and stolen (kernel private).
  CHECK(f.region_count == 2 && f.regions[0].memory_class == 0 && f.regions[0].unallocated_size == (uint64_t{6} << 30));
  CHECK(f.regions[1].kernel_private && f.regions[1].probed_size == (64u << 20));

  // Only the engines that started are reported.
  XeLpI915Inputs in = inputs();
  in.engines_started = kStartedRcs0 | kStartedVcs2;
  CHECK(make_xelp_i915_facts(id, tgl_topology(), in, &f) == MemStatus::Ok && f.engine_count == 2);
  CHECK(f.find_engine(2, 0) && f.find_engine(2, 0)->logical_instance == 0 && param(f, u::kI915ParamHasBsd2, &v) == 0 && v == 0);
}

static void test_dg1_and_guc() {
  const XeLpIdentity id = id_for(0x4905);
  XeLpTopology t = tgl_topology();
  t.dss_mask = 0x3f;
  t.eu_mask = 0xffff;
  XeLpI915Inputs in = inputs();
  in.local_memory_bytes = uint64_t{4} << 30;
  in.local_memory_visible = uint64_t{256} << 20;
  in.local_memory_free = uint64_t{3} << 30;
  in.guc_submission = true;
  in.huc_status = 1;
  I915DeviceFacts f;
  CHECK(make_xelp_i915_facts(id, t, in, &f) == MemStatus::Ok);
  CHECK(f.region_count == 3 && f.regions[1].memory_class == 1 && f.regions[1].probed_size == (uint64_t{4} << 30));
  CHECK(f.regions[1].probed_cpu_visible_size == (uint64_t{256} << 20) && f.regions[1].unallocated_cpu_visible_size == (uint64_t{256} << 20));
  CHECK(f.regions[2].kernel_private && f.regions[2].memory_instance == 1);
  CHECK(f.guc_submission && f.device.graphics_version == 1210);
  int32_t v = 0;
  CHECK(param(f, u::kI915ParamHucStatus, &v) == 0 && v == 1 && param(f, u::kI915ParamEuTotal, &v) == 0 && v == 96);
  // DG1 without local memory, an integrated part with it: refused.
  in.local_memory_bytes = 0;
  in.local_memory_visible = in.local_memory_free = 0;
  CHECK(make_xelp_i915_facts(id, t, in, &f) == MemStatus::BadArgument);
  XeLpI915Inputs igpu = inputs();
  igpu.local_memory_bytes = 1u << 30;
  CHECK(make_xelp_i915_facts(id_for(0x9a49), tgl_topology(), igpu, &f) == MemStatus::BadArgument);
}

static void test_failures() {
  const XeLpIdentity id = id_for(0x9a49);
  I915DeviceFacts f;
  f.engine_count = 77;   // untouched on failure
  XeLpI915Inputs in = inputs();
  XeLpTopology t = tgl_topology();
  t.video = 0x1;   // VCS2 fused off but reported started
  CHECK(make_xelp_i915_facts(id, t, in, &f) == MemStatus::BadArgument && f.engine_count == 77);
  t = tgl_topology();
  t.dss_mask = 0;
  CHECK(make_xelp_i915_facts(id, t, in, &f) == MemStatus::BadArgument);
  t.dss_mask = 0x40;   // DSS 6 on a 6-DSS part
  CHECK(make_xelp_i915_facts(id, t, in, &f) == MemStatus::BadArgument);
  t = tgl_topology();
  t.eu_mask = 0;
  CHECK(make_xelp_i915_facts(id, t, in, &f) == MemStatus::BadArgument);
  in.cs_timestamp_hz = 0;
  CHECK(make_xelp_i915_facts(id, tgl_topology(), in, &f) == MemStatus::BadArgument);
  in = inputs();
  in.system_memory_free = in.system_memory_bytes + 1;
  CHECK(make_xelp_i915_facts(id, tgl_topology(), in, &f) == MemStatus::BadArgument);
  in = inputs();
  in.system_memory_bytes = 0;
  in.system_memory_free = 0;
  CHECK(make_xelp_i915_facts(id, tgl_topology(), in, &f) == MemStatus::BadArgument);
  CHECK(make_xelp_i915_facts(XeLpIdentity{}, tgl_topology(), inputs(), &f) == MemStatus::BadArgument);
  CHECK(make_xelp_i915_facts(id, tgl_topology(), inputs(), nullptr) == MemStatus::BadArgument && f.engine_count == 77);
  // A GT1 part (2 DSS) with a DSS mask beyond it.
  XeLpIdentity gt1;
  CHECK(identify(kIntelVendor, 0x9a60, 0, &gt1));
  t = tgl_topology();
  t.dss_mask = 0x7;
  CHECK(features_of(gt1).max_dss == 2);
  CHECK(make_xelp_i915_facts(gt1, t, inputs(), &f) == MemStatus::BadArgument);
}

int main() {
  test_tiger_lake();
  test_dg1_and_guc();
  test_failures();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpI915Test: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpI915Test: all passed\n");
  return 0;
}
