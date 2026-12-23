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

// The i915 device facts of the Gen8 parts (docs/Hardware/Intel/Gen8Broadwell.md section 17), answered through the memory-and-submission
// unit's GETPARAM: topology from the fuses, engines in the uabi order, LLC per platform, the 12.5 MHz timestamp, the regions.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8I915.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiI915.hpp"

using namespace hardware::intel_gen8;
using hardware::intel_mem::I915DeviceFacts;
using hardware::intel_mem::I915EngineClass;
using hardware::intel_mem::IntelMemCaller;
namespace u = hardware::intel_mem::uapi_i915;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

int32_t param(const I915DeviceFacts& f, uint32_t p) {
  int32_t v = -12345;
  const int32_t r = hardware::intel_mem::i915_getparam_value(f, IntelMemCaller{}, static_cast<int32_t>(p), &v);
  return r == 0 ? v : r - 1000000;   // errors show up as a value far from any answer
}

Gen8Topology full_topology(const Gen8DeviceInfo& d) {
  Gen8Topology t;
  for (uint32_t s = 0; s < d.max_slices; ++s) {
    t.slice_mask |= static_cast<uint8_t>(1u << s);
    t.subslice_mask[s] = static_cast<uint8_t>((1u << d.max_subslices_per_slice) - 1u);
    for (uint32_t ss = 0; ss < d.max_subslices_per_slice; ++ss) {
      t.eu_mask[s][ss] = static_cast<uint8_t>((1u << d.max_eus_per_subslice) - 1u);
      t.eus += d.max_eus_per_subslice;
    }
    t.subslices += d.max_subslices_per_slice;
  }
  t.slices = d.max_slices;
  return t;
}

Gen8I915Inputs inputs_for(const Gen8DeviceInfo& d) {
  Gen8I915Inputs in;
  in.revision = 0x09;
  in.engines_started = gen8_engines(d);
  in.system_memory_bytes = 8ull << 30;
  in.system_memory_free = 6ull << 30;
  in.stolen_bytes = 32ull << 20;
  return in;
}

const Gen8DeviceInfo* device_with(Gen8Platform platform, Gen8Gt gt) {
  for (uint32_t i = 0; i < gen8_device_count(); ++i) {
    const Gen8DeviceInfo& d = gen8_device_at(i);
    if (d.platform == platform && d.gt == gt) return &d;
  }
  return nullptr;
}

void test_broadwell_gt2() {
  const Gen8DeviceInfo* d = device_with(Gen8Platform::Broadwell, Gen8Gt::Gt2);
  CHECK(d != nullptr);
  if (d == nullptr) return;
  const Gen8Topology t = full_topology(*d);
  I915DeviceFacts f;
  CHECK(make_gen8_i915_facts(*d, t, inputs_for(*d), &f) == MemStatus::Ok);
  CHECK(f.pci_device_id == d->device_id && f.pci_revision == 0x09);
  CHECK(param(f, u::kI915ParamChipsetId) == d->device_id);
  CHECK(param(f, u::kI915ParamRevision) == 0x09);
  CHECK(param(f, u::kI915ParamHasLlc) == 1);
  CHECK(param(f, u::kI915ParamHasWt) == 0);
  CHECK(param(f, u::kI915ParamCsTimestampFrequency) == 12'500'000);
  CHECK(param(f, u::kI915ParamOaTimestampFrequency) == 12'500'000);
  CHECK(param(f, u::kI915ParamEuTotal) == static_cast<int32_t>(t.eus));
  CHECK(param(f, u::kI915ParamSubsliceTotal) == static_cast<int32_t>(t.subslices));
  CHECK(param(f, u::kI915ParamSliceMask) == t.slice_mask);
  CHECK(param(f, u::kI915ParamSubsliceMask) == t.subslice_mask[0]);
  CHECK(param(f, u::kI915ParamHasBsd) == 1);
  CHECK(param(f, u::kI915ParamHasBsd2) == 0);   // VCS1 only on GT3
  CHECK(param(f, u::kI915ParamHasBlt) == 1);
  CHECK(param(f, u::kI915ParamHasVebox) == 1);
  CHECK(param(f, u::kI915ParamHasAliasingPpgtt) == 2);   // full PPGTT (17)
  CHECK(param(f, u::kI915ParamHasGpuReset) == 2);        // engine reset (15.4)
  // Engines in the uabi order: render, copy, video, video enhance.
  CHECK(f.engine_count == 4);
  CHECK(f.engines[0].engine_class == I915EngineClass::Render && f.engines[0].has_context_image);
  CHECK(f.engines[1].engine_class == I915EngineClass::Copy);
  CHECK(f.engines[2].engine_class == I915EngineClass::Video && f.engines[2].capabilities == 0);
  CHECK(f.engines[3].engine_class == I915EngineClass::VideoEnhance && f.engines[3].capabilities == 0);
  // Regions: system memory, stolen (kernel-private).
  CHECK(f.region_count == 2);
  CHECK(f.regions[0].memory_class == 0 && f.regions[0].probed_size == (8ull << 30) && f.regions[0].unallocated_size == (6ull << 30));
  CHECK(f.regions[1].kernel_private && f.regions[1].probed_size == (32ull << 20));
  // A fused-off subslice and EUs show in the masks.
  Gen8Topology fused = t;
  fused.subslice_mask[0] = 0x3;
  fused.eu_mask[0][2] = 0;
  fused.eu_mask[0][1] = 0x7f;
  fused.eus = d->max_eus_per_subslice + 7;
  fused.subslices = 2;
  CHECK(make_gen8_i915_facts(*d, fused, inputs_for(*d), &f) == MemStatus::Ok);
  CHECK(param(f, u::kI915ParamEuTotal) == static_cast<int32_t>(fused.eus));
  CHECK(param(f, u::kI915ParamSubsliceMask) == 0x3);
  CHECK(f.topology.max_slices == 3 && f.topology.max_subslices == 3 && f.topology.max_eus_per_subslice == 8);
}

void test_broadwell_gt3_edram() {
  const Gen8DeviceInfo* d = device_with(Gen8Platform::Broadwell, Gen8Gt::Gt3);
  CHECK(d != nullptr && d->has_vcs1);
  if (d == nullptr) return;
  Gen8Topology t = full_topology(*d);
  t.has_edram = true;
  I915DeviceFacts f;
  CHECK(make_gen8_i915_facts(*d, t, inputs_for(*d), &f) == MemStatus::Ok);
  CHECK(param(f, u::kI915ParamHasBsd2) == 1);
  CHECK(param(f, u::kI915ParamHasWt) == 1);
  CHECK(param(f, u::kI915ParamSliceMask) == 0x3);
  CHECK(f.engine_count == 5);
  CHECK(f.engines[2].engine_class == I915EngineClass::Video && f.engines[2].instance == 0 && f.engines[2].logical_instance == 0);
  CHECK(f.engines[3].engine_class == I915EngineClass::Video && f.engines[3].instance == 1 && f.engines[3].logical_instance == 1);
  // Only VCS1 came up: it is the first video engine for user space, logical instance 0.
  Gen8I915Inputs in = inputs_for(*d);
  in.engines_started = static_cast<Gen8EngineMask>(engine_bit(Gen8Engine::Rcs) | engine_bit(Gen8Engine::Vcs1));
  CHECK(make_gen8_i915_facts(*d, t, in, &f) == MemStatus::Ok);
  CHECK(f.engine_count == 2 && f.engines[1].instance == 0 && f.engines[1].logical_instance == 0);
  CHECK(param(f, u::kI915ParamHasBsd) == 1 && param(f, u::kI915ParamHasBsd2) == 0 && param(f, u::kI915ParamHasBlt) == 0);
}

void test_cherryview() {
  const Gen8DeviceInfo* d = device_with(Gen8Platform::Cherryview, Gen8Gt::Cherryview);
  CHECK(d != nullptr);
  if (d == nullptr) return;
  Gen8Topology t = full_topology(*d);
  t.has_edram = true;   // never on Cherryview: ignored
  I915DeviceFacts f;
  CHECK(make_gen8_i915_facts(*d, t, inputs_for(*d), &f) == MemStatus::Ok);
  CHECK(param(f, u::kI915ParamHasLlc) == 0);   // 17 "Coherency"
  CHECK(param(f, u::kI915ParamHasWt) == 0);
  CHECK(param(f, u::kI915ParamCsTimestampFrequency) == 12'500'000);
  CHECK(param(f, u::kI915ParamHasBsd2) == 0);
  CHECK(f.engine_count == 4);
  CHECK(f.topology.max_slices == 1 && f.topology.max_subslices == 2 && f.topology.max_eus_per_subslice == 8);
  Gen8Topology wide = t;
  wide.subslice_mask[0] = 0x7;   // CHV_FUSE_GT has two subslices
  wide.eu_mask[0][2] = 0xff;
  wide.eus += 8;
  CHECK(make_gen8_i915_facts(*d, wide, inputs_for(*d), &f) == MemStatus::BadArgument);
}

void test_refusals() {
  const Gen8DeviceInfo* d = device_with(Gen8Platform::Broadwell, Gen8Gt::Gt2);
  if (d == nullptr) return;
  const Gen8Topology t = full_topology(*d);
  I915DeviceFacts f;
  f.pci_device_id = 0x4242;
  CHECK(make_gen8_i915_facts(*d, t, inputs_for(*d), nullptr) == MemStatus::BadArgument);
  Gen8I915Inputs in = inputs_for(*d);
  in.engines_started |= engine_bit(Gen8Engine::Vcs1);   // GT2 has no VCS1
  CHECK(make_gen8_i915_facts(*d, t, in, &f) == MemStatus::BadArgument);
  in = inputs_for(*d);
  in.system_memory_bytes = 0;
  CHECK(make_gen8_i915_facts(*d, t, in, &f) == MemStatus::BadArgument);
  in = inputs_for(*d);
  in.system_memory_free = in.system_memory_bytes + 1;
  CHECK(make_gen8_i915_facts(*d, t, in, &f) == MemStatus::BadArgument);
  Gen8Topology bad = t;
  bad.slice_mask = 0;
  CHECK(make_gen8_i915_facts(*d, bad, inputs_for(*d), &f) == MemStatus::BadArgument);
  bad = t;
  bad.slice_mask = 0x9;   // GEN8_FUSE2 has three slice bits
  CHECK(make_gen8_i915_facts(*d, bad, inputs_for(*d), &f) == MemStatus::BadArgument);
  bad = t;
  bad.eu_mask[0][0] = 0;   // a present subslice without EUs
  CHECK(make_gen8_i915_facts(*d, bad, inputs_for(*d), &f) == MemStatus::BadArgument);
  bad = t;
  bad.eus += 1;            // counts and masks disagree
  CHECK(make_gen8_i915_facts(*d, bad, inputs_for(*d), &f) == MemStatus::BadArgument);
  CHECK(f.pci_device_id == 0x4242);   // untouched on every failure
}

}  // namespace

int main() {
  test_broadwell_gt2();
  test_broadwell_gt3_edram();
  test_cherryview();
  test_refusals();
  if (g_failed != 0) {
    printf("IntelGen8I915Test: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8I915Test: passed\n");
  return 0;
}
