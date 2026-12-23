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

// The i915 information ioctls of the Intel memory-and-submission unit (MemoryAndSubmission.md 17.1, IoctlSemantics 1.1, 1.2, 1.13,
// 1.14): the extension-chain walker, GETPARAM for every parameter, QUERY with every item type, its two-call pattern, every error that
// lands in an item and every error that fails the call, the topology byte layout worked out by hand, every truncated length and every
// bit flip of an item, every EFAULT, REG_READ against the GT register model, and several threads asking at once.
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "FakeIntelMemRig.hpp"
#include "FakeIntelMemUser.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"

using namespace hardware::intel_mem;
namespace u = hardware::intel_mem::uapi_i915;
using drivertest::FakeIntelMemUser;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kArgs = 0x10000;     // item arrays, extension headers
constexpr uint64_t kData = 0x20000;     // query data
constexpr uint64_t kValue = 0x30000;    // GETPARAM's int

// A Skylake GT2 as the family unit would describe it: one slice of three subslices (of four possible) with 8, 8 and 7 EUs; render,
// copy, two video decode engines (the first with HEVC and SFC), one video enhance (SFC); system memory only.
I915DeviceFacts skylake_facts() {
  I915DeviceFacts f = make_i915_facts(make_device(Platform::Skylake, 7), 0x1912);
  f.topology.max_slices = 1;
  f.topology.max_subslices = 4;
  f.topology.max_eus_per_subslice = 8;
  CHECK(f.topology.set_subslice(0, 0, 0xff));
  CHECK(f.topology.set_subslice(0, 1, 0xff));
  CHECK(f.topology.set_subslice(0, 3, 0x7f));
  CHECK(f.add_engine(I915EngineClass::Render, 0, true, 0));
  CHECK(f.add_engine(I915EngineClass::Copy, 0, true, 0));
  CHECK(f.add_engine(I915EngineClass::Video, u::kI915VideoClassCapabilityHevc | u::kI915VideoAndEnhanceClassCapabilitySfc, true, 0));
  CHECK(f.add_engine(I915EngineClass::Video, 0, true, 1));
  CHECK(f.add_engine(I915EngineClass::VideoEnhance, u::kI915VideoAndEnhanceClassCapabilitySfc, true, 0));
  I915RegionFacts sys;
  sys.probed_size = 8ull << 30;
  sys.probed_cpu_visible_size = 8ull << 30;
  sys.unallocated_size = 5ull << 30;
  sys.unallocated_cpu_visible_size = 5ull << 30;
  CHECK(f.add_region(sys));
  f.cs_timestamp_hz = 12'000'000;
  f.oa_timestamp_hz = 12'000'000;
  f.huc_status = 1;
  f.pxp_status = -err::kNoDev;
  return f;
}

// A DG2 with local memory, a kernel-private stolen region and geometry subslices, run through the GuC.
I915DeviceFacts dg2_facts() {
  I915DeviceFacts f = make_i915_facts(make_device(Platform::Dg2, 8), 0x56a0);
  f.topology.max_slices = 1;
  f.topology.max_subslices = 32;
  f.topology.max_eus_per_subslice = 16;
  for (uint32_t ss = 0; ss < 32; ++ss) CHECK(f.topology.set_subslice(0, ss, 0xffff, ss < 16));
  CHECK(f.add_engine(I915EngineClass::Render, 0, true, 0));
  CHECK(f.add_engine(I915EngineClass::Compute, 0, true, 0));
  CHECK(f.add_engine(I915EngineClass::Copy, 0, true, 0));
  I915RegionFacts sys;
  sys.probed_size = 16ull << 30;
  sys.unallocated_size = 10ull << 30;
  sys.unallocated_cpu_visible_size = 10ull << 30;
  CHECK(f.add_region(sys));
  I915RegionFacts stolen;
  stolen.memory_class = 1;
  stolen.memory_instance = 1;
  stolen.probed_size = 64ull << 20;
  stolen.kernel_private = true;
  CHECK(f.add_region(stolen));
  I915RegionFacts vram;
  vram.memory_class = 1;
  vram.memory_instance = 0;
  vram.probed_size = 16ull << 30;
  vram.probed_cpu_visible_size = 256ull << 20;
  vram.unallocated_size = 15ull << 30;
  vram.unallocated_cpu_visible_size = 200ull << 20;
  CHECK(f.add_region(vram));
  f.guc_submission = true;
  f.has_guc_version = true;
  f.guc_major = 1;
  f.guc_minor = 13;
  f.guc_patch = 2;
  return f;
}

int32_t getparam(const I915DeviceFacts& f, int32_t param, int32_t* value, IntelMemCaller caller = {}) {
  return i915_getparam_value(f, caller, param, value);
}

// Runs one query of one item at kArgs with data at kData; returns the ioctl's result and leaves the item's written length in *length.
int32_t query_one(const I915DeviceFacts& f, FakeIntelMemUser& user, uint64_t query_id, int32_t length, uint32_t flags, int32_t* out_length,
                  IntelMemCaller caller = {}) {
  u::I915QueryItem item{};
  item.query_id = query_id;
  item.length = length;
  item.flags = flags;
  item.data_ptr = kData;
  user.put(kArgs, item);
  u::I915Query q{};
  q.num_items = 1;
  q.items_ptr = kArgs;
  const int32_t r = i915_query(f, caller, q, user);
  *out_length = user.get<u::I915QueryItem>(kArgs).length;
  return r;
}

void fresh(FakeIntelMemUser& user) {
  user.map(kArgs, 0x1000);
  user.map(kData, 0x4000);
  user.map(kValue, 8);
}

void test_extensions() {
  FakeIntelMemUser user;
  user.map(kArgs, 0x10000);
  auto put_ext = [&](uint64_t at, uint64_t next, uint32_t name) {
    u::I915UserExtension e{};
    e.next_extension = next;
    e.name = name;
    user.put(at, e);
  };
  // Three links, visited in order.
  put_ext(kArgs, kArgs + 64, 7);
  put_ext(kArgs + 64, kArgs + 128, 8);
  put_ext(kArgs + 128, 0, 9);
  std::vector<uint32_t> seen;
  CHECK(walk_i915_extensions(user, kArgs, [&](uint32_t name, uint64_t at, const u::I915UserExtension&) {
          seen.push_back(name);
          CHECK(at == kArgs + 64 * (name - 7));
          return 0;
        }) == 0);
  CHECK((seen == std::vector<uint32_t>{7, 8, 9}));
  // A pointer of 0: nothing.
  CHECK(walk_i915_extensions(user, 0, [&](uint32_t, uint64_t, const u::I915UserExtension&) { return -err::kInval; }) == 0);
  // The handler's error ends the walk.
  int calls = 0;
  CHECK(walk_i915_extensions(user, kArgs, [&](uint32_t name, uint64_t, const u::I915UserExtension&) {
          ++calls;
          return name == 8 ? -err::kInval : 0;
        }) == -err::kInval);
  CHECK(calls == 2);
  // flags or a reserved word non-zero: EINVAL, before the handler sees the link.
  for (uint32_t word = 0; word < 5; ++word) {
    u::I915UserExtension e{};
    e.name = 1;
    if (word == 0) e.flags = 1; else e.rsvd[word - 1] = 0x100;
    user.put(kArgs + 0x1000, e);
    bool called = false;
    CHECK(walk_i915_extensions(user, kArgs + 0x1000, [&](uint32_t, uint64_t, const u::I915UserExtension&) { called = true; return 0; }) ==
          -err::kInval);
    CHECK(!called);
  }
  // Unreadable link: EFAULT (first, and in the middle of the chain).
  CHECK(walk_i915_extensions(user, 0x900000, [](uint32_t, uint64_t, const u::I915UserExtension&) { return 0; }) == -err::kFault);
  put_ext(kArgs + 0x2000, 0x900000, 1);
  CHECK(walk_i915_extensions(user, kArgs + 0x2000, [](uint32_t, uint64_t, const u::I915UserExtension&) { return 0; }) == -err::kFault);
  // A next pointer whose header would wrap the address space: EFAULT.
  put_ext(kArgs + 0x3000, ~uint64_t{0} - 8, 1);
  CHECK(walk_i915_extensions(user, kArgs + 0x3000, [](uint32_t, uint64_t, const u::I915UserExtension&) { return 0; }) == -err::kFault);
  // 512 links pass, 513 are E2BIG; a loop is stopped the same way.
  for (uint32_t i = 0; i < 513; ++i) put_ext(kArgs + 0x4000 + 32ull * i, i + 1 < 513 ? kArgs + 0x4000 + 32ull * (i + 1) : 0, i);
  uint32_t links = 0;
  CHECK(walk_i915_extensions(user, kArgs + 0x4000 + 32, [&](uint32_t, uint64_t, const u::I915UserExtension&) { ++links; return 0; }) == 0);
  CHECK(links == 512);
  CHECK(walk_i915_extensions(user, kArgs + 0x4000, [](uint32_t, uint64_t, const u::I915UserExtension&) { return 0; }) == -err::kTooBig);
  put_ext(kArgs, kArgs, 1);   // points at itself
  CHECK(walk_i915_extensions(user, kArgs, [](uint32_t, uint64_t, const u::I915UserExtension&) { return 0; }) == -err::kTooBig);
}

void test_facts() {
  const I915DeviceFacts ivb = make_i915_facts(make_device(Platform::IvyBridge), 0x0166);
  CHECK(ivb.has_llc && !ivb.has_wt && ivb.has_coherent_ggtt && ivb.fence_count == 32 && !ivb.has_secure_batches);
  CHECK(ivb.cmd_parser_version == 10 && ivb.scheduler_caps == 0 && ivb.has_gpu_reset && !ivb.has_engine_reset);
  CHECK(i915_ppgtt_level(ivb.device) == 1);
  const I915DeviceFacts skl = make_i915_facts(make_device(Platform::Skylake), 0x1912);
  CHECK(skl.scheduler_caps == 0x1f && skl.has_engine_reset && skl.has_coherent_ggtt && skl.cmd_parser_version == 10);
  CHECK(i915_ppgtt_level(skl.device) == 2);
  const I915DeviceFacts bdw = make_i915_facts(make_device(Platform::Broadwell), 0x1616);
  CHECK(bdw.scheduler_caps == 0x1b && bdw.cmd_parser_version == 0);   // no preemption on gen 8; no parser
  const I915DeviceFacts g965 = make_i915_facts(make_device(Platform::I965G), 0x29a2);
  CHECK(g965.has_secure_batches && !g965.has_llc && i915_ppgtt_level(g965.device) == 0 && g965.fence_count == 16);
  const I915DeviceFacts i830 = make_i915_facts(make_device(Platform::I830), 0x3577);
  CHECK(!i830.has_gpu_reset && !i830.has_coherent_ggtt && i830.fence_count == 8);
  const I915DeviceFacts bxt = make_i915_facts(make_device(Platform::Broxton), 0x5a84);
  CHECK(!bxt.has_llc && !bxt.has_coherent_ggtt);
  const I915DeviceFacts mtl = make_i915_facts(make_device(Platform::MeteorLake), 0x7d55);
  CHECK(!mtl.has_llc && mtl.fence_count == 0 && !mtl.has_coherent_ggtt && mtl.cmd_parser_version == 0);
  IntelMemDevice hsw = make_device(Platform::Haswell);
  hsw.has_edram = true;
  CHECK(make_i915_facts(hsw, 0x0d26).has_wt);
  // OA timestamp: shifted on DG2 and 12.70 to 12.74 (CTC shift in RPM_CONFIG0 bits 2:1), else the CS clock.
  CHECK(oa_timestamp_frequency(make_device(Platform::Skylake), 12'000'000, 0x6) == 12'000'000);
  CHECK(oa_timestamp_frequency(make_device(Platform::Dg2), 19'200'000, 3u << 1) == 19'200'000);
  CHECK(oa_timestamp_frequency(make_device(Platform::Dg2), 19'200'000, 0) == 19'200'000u * 8);
  CHECK(oa_timestamp_frequency(make_device(Platform::MeteorLake), 19'200'000, 2u << 1) == 19'200'000u * 2);
  // Engine instances count per class; the table is bounded.
  I915DeviceFacts f = make_i915_facts(make_device(Platform::TigerLake), 0x9a49);
  CHECK(f.add_engine(I915EngineClass::Video, 0, true, 0) && f.add_engine(I915EngineClass::Render, 0, true, 0) &&
        f.add_engine(I915EngineClass::Video, 0, true, 2));
  CHECK(f.engines[2].instance == 1 && f.engines[1].instance == 0 && f.find_engine(2, 1) == &f.engines[2] && f.find_engine(2, 2) == nullptr);
  for (uint32_t i = 3; i < I915DeviceFacts::kMaxEngines; ++i) CHECK(f.add_engine(I915EngineClass::Copy, 0, false, 0));
  CHECK(!f.add_engine(I915EngineClass::Copy, 0, false, 0));
  I915Topology t;
  CHECK(!t.set_subslice(8, 0, 1) && !t.set_subslice(0, 64, 1));
}

void test_getparam() {
  const I915DeviceFacts f = skylake_facts();
  int32_t v = -99;
  // Retired: ENODEV. Unknown: EINVAL. Nothing written on failure.
  for (int32_t p : {1, 2, 3, 14}) {
    v = -99;
    CHECK(getparam(f, p, &v) == -err::kNoDev && v == -99);
  }
  for (int32_t p : {0, 60, 61, -1, 0x7fffffff}) CHECK(getparam(f, p, &v) == -err::kInval);
  struct Expect {
    int32_t param, value;
  };
  const Expect skl[] = {
      {4, 0x1912}, {32, 7}, {6, 32}, {7, 0}, {10, 1}, {11, 1}, {22, 1}, {31, 1}, {17, 1}, {27, 0}, {18, 2}, {20, 1}, {23, 0}, {28, 10},
      {33, 3}, {34, 23}, {35, 2}, {36, 0}, {38, 0}, {39, 0}, {42, 1}, {40, 5}, {41, 0x1f}, {30, 1}, {5, 1}, {8, 1}, {9, 1}, {12, 1},
      {13, 1}, {15, 1}, {16, 1}, {19, 1}, {21, 1}, {24, 1}, {25, 1}, {26, 1}, {29, 1}, {37, 1}, {43, 1}, {44, 1}, {45, 1}, {48, 1},
      {49, 1}, {53, 1}, {55, 1}, {56, 1}, {59, -err::kInval}, {50, 0x0f}, {46, 1}, {47, 0x0b}, {51, 12'000'000}, {52, 1}, {54, 7},
      {57, 12'000'000},
  };
  for (const Expect& e : skl) {
    v = -99;
    const int32_t r = getparam(f, e.param, &v);
    CHECK(r == 0);
    if (v != e.value) printf("  param %d: %d, expected %d\n", e.param, v, e.value);
    CHECK(v == e.value);
  }
  CHECK(getparam(f, 58, &v) == -err::kNoDev);   // PXP status passes its error on
  // Every parameter answers or fails with one of the documented errors.
  for (int32_t p = -2; p < 70; ++p) {
    const int32_t r = getparam(f, p, &v);
    CHECK(r == 0 || r == -err::kNoDev || r == -err::kInval);
  }
  // Secure batches: gen 2 to 5 and CAP_SYS_ADMIN only.
  const I915DeviceFacts ilk = make_i915_facts(make_device(Platform::Ironlake), 0x0046);
  IntelMemCaller admin;
  admin.sys_admin = true;
  CHECK(getparam(ilk, 23, &v) == 0 && v == 0);
  CHECK(getparam(ilk, 23, &v, admin) == 0 && v == 1);
  CHECK(getparam(f, 23, &v, admin) == 0 && v == 0);
  // No topology known: ENODEV for the four topology parameters.
  CHECK(getparam(ilk, 33, &v) == -err::kNoDev && getparam(ilk, 34, &v) == -err::kNoDev && getparam(ilk, 46, &v) == -err::kNoDev &&
        getparam(ilk, 47, &v) == -err::kNoDev);
  // From 12.55 the masks are refused (EINVAL); the totals still answer.
  const I915DeviceFacts dg2 = dg2_facts();
  CHECK(getparam(dg2, 46, &v) == -err::kInval && getparam(dg2, 47, &v) == -err::kInval);
  CHECK(getparam(dg2, 33, &v) == 0 && v == 32 && getparam(dg2, 34, &v) == 0 && v == 512);
  CHECK(getparam(dg2, 59, &v) == 0 && v == 1);                 // context frequency hint with GuC submission
  CHECK(getparam(dg2, 10, &v) == 0 && v == 0);                 // no video engine listed
  CHECK(getparam(dg2, 50, &v) == 0 && v == ((1 << 0) | (1 << 4) | (1 << 1)));
  // Reset: 0 without hang checking, 1 without engine reset.
  I915DeviceFacts g = f;
  g.has_engine_reset = false;
  CHECK(getparam(g, 35, &v) == 0 && v == 1);
  g.hangcheck = false;
  CHECK(getparam(g, 35, &v) == 0 && v == 0);
  // HuC status error passes through; PXP status value; PERF_REVISION 6 with the Meteor Lake quirk.
  g.huc_status = -err::kNoDev;
  CHECK(getparam(g, 42, &v) == -err::kNoDev);
  g.pxp_status = 2;
  CHECK(getparam(g, 58, &v) == 0 && v == 2);
  g.media_c6_before_c0 = true;
  CHECK(getparam(g, 54, &v) == 0 && v == 6);
  // Ring-buffer Ivy Bridge: aliasing PPGTT, scheduler 0, semaphores 0, context isolation from the render context only.
  I915DeviceFacts ivb = make_i915_facts(make_device(Platform::IvyBridge), 0x0166);
  CHECK(ivb.add_engine(I915EngineClass::Render, 0, true, 0) && ivb.add_engine(I915EngineClass::Copy, 0, false, 0));
  CHECK(getparam(ivb, 18, &v) == 0 && v == 1 && getparam(ivb, 41, &v) == 0 && v == 0 && getparam(ivb, 20, &v) == 0 && v == 0);
  CHECK(getparam(ivb, 50, &v) == 0 && v == 1 && getparam(ivb, 6, &v) == 0 && v == 32);

  // The ioctl form: the value goes to user memory as one int; EFAULT when it cannot.
  FakeIntelMemUser user;
  fresh(user);
  user.put<uint64_t>(kValue, 0xAAAAAAAAAAAAAAAAull);
  u::I915Getparam arg{};
  arg.param = 4;
  arg.value = kValue;
  CHECK(i915_getparam(f, {}, arg, user) == 0);
  CHECK(user.get<uint64_t>(kValue) == 0xAAAAAAAA00001912ull);
  arg.value = kValue + 6;   // runs past the mapping
  CHECK(i915_getparam(f, {}, arg, user) == -err::kFault);
  arg.value = 0;
  CHECK(i915_getparam(f, {}, arg, user) == -err::kFault);
  user.set_writable(kValue, false);
  arg.value = kValue;
  CHECK(i915_getparam(f, {}, arg, user) == -err::kFault);
  arg.param = 1;   // the parameter's error comes first
  CHECK(i915_getparam(f, {}, arg, user) == -err::kNoDev);
}

// The topology bytes worked out by hand for skylake_facts(): max 1 slice, 4 subslices, 8 EUs; slices 0, subslices 0, 1, 3.
void test_query_topology() {
  const I915DeviceFacts f = skylake_facts();
  FakeIntelMemUser user;
  fresh(user);
  int32_t length = 0;
  // 16 header + 1 slice byte + 1 x 1 subslice byte + 1 x 4 x 1 EU bytes.
  CHECK(i915_topology_length(f.topology) == 22);
  CHECK(query_one(f, user, 1, 0, 0, &length) == 0 && length == 22);
  for (int32_t short_len = 1; short_len < 22; ++short_len) {
    CHECK(query_one(f, user, 1, short_len, 0, &length) == 0 && length == -err::kInval);
  }
  std::vector<uint8_t> poison(64, 0xee);
  user.poke(kData, poison.data(), poison.size());
  CHECK(query_one(f, user, 1, 22, 0, &length) == 0 && length == 22);
  const u::I915QueryTopologyInfo t = user.get<u::I915QueryTopologyInfo>(kData);
  CHECK(t.flags == 0 && t.max_slices == 1 && t.max_subslices == 4 && t.max_eus_per_subslice == 8);
  CHECK(t.subslice_offset == 1 && t.subslice_stride == 1 && t.eu_offset == 2 && t.eu_stride == 1);
  uint8_t data[8] = {};
  user.peek(kData + 16, data, sizeof(data));
  const uint8_t want[8] = {0x01, 0x0b, 0xff, 0xff, 0x00, 0x7f, 0xee, 0xee};   // nothing written past the 22 bytes
  CHECK(memcmp(data, want, sizeof(want)) == 0);
  // A larger (or negative, i.e. huge) length is answered with the size.
  CHECK(query_one(f, user, 1, 4000, 0, &length) == 0 && length == 22);
  CHECK(query_one(f, user, 1, -5, 0, &length) == 0 && length == 22);
  // flags: EINVAL.
  CHECK(query_one(f, user, 1, 22, 1, &length) == 0 && length == -err::kInval);
  // Data unwritable / unreadable: EFAULT in the item.
  user.set_writable(kData, false);
  CHECK(query_one(f, user, 1, 22, 0, &length) == 0 && length == -err::kFault);
  user.set_writable(kData, true);
  {
    u::I915QueryItem item{};
    item.query_id = 1;
    item.length = 22;
    item.data_ptr = 0x7000000;
    user.put(kArgs, item);
    u::I915Query q{};
    q.num_items = 1;
    q.items_ptr = kArgs;
    CHECK(i915_query(f, {}, q, user) == 0 && user.get<u::I915QueryItem>(kArgs).length == -err::kFault);
  }
  // No topology: ENODEV.
  const I915DeviceFacts ilk = make_i915_facts(make_device(Platform::Ironlake), 0x0046);
  CHECK(query_one(ilk, user, 1, 0, 0, &length) == 0 && length == -err::kNoDev);

  // DG2: 1 slice, 32 subslices (stride 4), 16 EUs (stride 2): 16 + 1 + 4 + 32 x 2 = 85 bytes.
  const I915DeviceFacts d = dg2_facts();
  CHECK(query_one(d, user, 1, 0, 0, &length) == 0 && length == 85);
  CHECK(query_one(d, user, 1, 85, 0, &length) == 0 && length == 85);
  uint8_t dd[69] = {};
  user.peek(kData + 16, dd, sizeof(dd));
  CHECK(dd[0] == 1 && dd[1] == 0xff && dd[2] == 0xff && dd[3] == 0xff && dd[4] == 0xff);
  bool eus_ok = true;
  for (uint32_t i = 5; i < 69; ++i) eus_ok &= dd[i] == 0xff;
  CHECK(eus_ok);
  const u::I915QueryTopologyInfo dt = user.get<u::I915QueryTopologyInfo>(kData);
  CHECK(dt.subslice_stride == 4 && dt.eu_offset == 5 && dt.eu_stride == 2);
  // Geometry subslices (12.55+): the render engine named in flags; only the first 16 subslices.
  CHECK(query_one(d, user, 6, 85, 0x0000'0000, &length) == 0 && length == 85);
  user.peek(kData + 16, dd, sizeof(dd));
  CHECK(dd[1] == 0xff && dd[2] == 0xff && dd[3] == 0 && dd[4] == 0);
  CHECK(query_one(d, user, 6, 85, 0x0000'0001, &length) == 0 && length == -err::kInval);   // copy engine
  CHECK(query_one(d, user, 6, 85, 0x0001'0000, &length) == 0 && length == -err::kInval);   // render instance 1: none
  CHECK(query_one(d, user, 6, 85, 0x0000'0100, &length) == 0 && length == 85);             // class 0x100: the low byte is 0
  CHECK(query_one(f, user, 6, 22, 0, &length) == 0 && length == -err::kNoDev);             // Skylake: before 12.55
}

void test_query_engines_regions() {
  const I915DeviceFacts f = skylake_facts();
  FakeIntelMemUser user;
  fresh(user);
  int32_t length = 0;
  const int32_t size = 16 + 5 * 56;
  CHECK(query_one(f, user, 2, 0, 0, &length) == 0 && length == size);
  CHECK(query_one(f, user, 2, size - 1, 0, &length) == 0 && length == -err::kInval);
  CHECK(query_one(f, user, 2, size, 0, &length) == 0 && length == size);
  const u::I915QueryEngineInfo h = user.get<u::I915QueryEngineInfo>(kData);
  CHECK(h.num_engines == 5);
  const u::I915EngineInfo e2 = user.get<u::I915EngineInfo>(kData + 16 + 2 * 56);
  CHECK(e2.engine.engine_class == 2 && e2.engine.engine_instance == 0 && e2.flags == 1 && e2.capabilities == 3 && e2.logical_instance == 0);
  const u::I915EngineInfo e3 = user.get<u::I915EngineInfo>(kData + 16 + 3 * 56);
  CHECK(e3.engine.engine_class == 2 && e3.engine.engine_instance == 1 && e3.capabilities == 0 && e3.logical_instance == 1);
  // The input header must be zero (num_engines and rsvd): a second call on the answered buffer is EINVAL.
  CHECK(query_one(f, user, 2, size, 0, &length) == 0 && length == -err::kInval);
  for (uint32_t word = 1; word < 4; ++word) {
    std::vector<uint8_t> zero(size, 0);
    user.poke(kData, zero.data(), zero.size());
    user.put<uint32_t>(kData + 4 * word, 1);
    CHECK(query_one(f, user, 2, size, 0, &length) == 0 && length == -err::kInval);
  }
  std::vector<uint8_t> zero(0x1000, 0);
  user.poke(kData, zero.data(), zero.size());
  CHECK(query_one(f, user, 2, size, 4, &length) == 0 && length == -err::kInval);   // flags

  // Memory regions: Skylake has system memory only. Not a perfmon caller: free sizes are the probed sizes.
  const int32_t rsize = 16 + 88;
  CHECK(query_one(f, user, 4, 0, 0, &length) == 0 && length == rsize);
  CHECK(query_one(f, user, 4, rsize, 0, &length) == 0 && length == rsize);
  u::I915MemoryRegionInfo r = user.get<u::I915MemoryRegionInfo>(kData + 16);
  CHECK(user.get<u::I915QueryMemoryRegions>(kData).num_regions == 1);
  CHECK(r.region.memory_class == 0 && r.probed_size == (8ull << 30) && r.unallocated_size == (8ull << 30) &&
        r.probed_cpu_visible_size == (8ull << 30) && r.unallocated_cpu_visible_size == (8ull << 30));
  user.poke(kData, zero.data(), zero.size());
  IntelMemCaller perf;
  perf.perfmon = true;
  CHECK(query_one(f, user, 4, rsize, 0, &length, perf) == 0 && length == rsize);
  r = user.get<u::I915MemoryRegionInfo>(kData + 16);
  CHECK(r.unallocated_size == (5ull << 30) && r.unallocated_cpu_visible_size == (5ull << 30));
  // DG2: the private stolen region is not reported; local memory reports its CPU-visible part.
  const I915DeviceFacts d = dg2_facts();
  user.poke(kData, zero.data(), zero.size());
  CHECK(query_one(d, user, 4, 0, 0, &length) == 0 && length == 16 + 2 * 88);
  CHECK(query_one(d, user, 4, 16 + 2 * 88, 0, &length, perf) == 0 && length == 16 + 2 * 88);
  CHECK(user.get<u::I915QueryMemoryRegions>(kData).num_regions == 2);
  r = user.get<u::I915MemoryRegionInfo>(kData + 16 + 88);
  CHECK(r.region.memory_class == 1 && r.region.memory_instance == 0 && r.probed_size == (16ull << 30) &&
        r.probed_cpu_visible_size == (256ull << 20) && r.unallocated_size == (15ull << 30) && r.unallocated_cpu_visible_size == (200ull << 20));
  r = user.get<u::I915MemoryRegionInfo>(kData + 16);
  CHECK(r.region.memory_class == 0 && r.probed_cpu_visible_size == (16ull << 30));   // system memory: visible = whole
  CHECK(query_one(d, user, 4, 16 + 2 * 88, 0, &length) == 0 && length == -err::kInval);   // num_regions left from the last answer
  user.poke(kData, zero.data(), zero.size());
  user.put<uint32_t>(kData + 12, 1);
  CHECK(query_one(d, user, 4, 16 + 2 * 88, 0, &length) == 0 && length == -err::kInval);
  CHECK(query_one(d, user, 4, 16 + 2 * 88, 1, &length) == 0 && length == -err::kInval);
}

void test_query_others() {
  FakeIntelMemUser user;
  fresh(user);
  int32_t length = 0;
  const I915DeviceFacts f = skylake_facts();
  // Hardware config blob: ENODEV without one; size; too short EINVAL; copied.
  CHECK(query_one(f, user, 5, 0, 0, &length) == 0 && length == -err::kNoDev);
  I915DeviceFacts d = dg2_facts();
  const uint8_t blob[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
  d.hwconfig = ConstByteView(blob, sizeof(blob));
  CHECK(query_one(d, user, 5, 0, 0, &length) == 0 && length == 12);
  CHECK(query_one(d, user, 5, 11, 0, &length) == 0 && length == -err::kInval);
  CHECK(query_one(d, user, 5, 100, 0, &length) == 0 && length == 12);
  uint8_t got[12] = {};
  user.peek(kData, got, sizeof(got));
  CHECK(memcmp(got, blob, sizeof(blob)) == 0);
  // GuC submission version: ENODEV without GuC submission; the input must be zero; the item's length becomes 0.
  CHECK(query_one(f, user, 7, 16, 0, &length) == 0 && length == -err::kNoDev);
  std::vector<uint8_t> zero(64, 0);
  user.poke(kData, zero.data(), zero.size());
  CHECK(query_one(d, user, 7, 0, 0, &length) == 0 && length == 16);
  CHECK(query_one(d, user, 7, 15, 0, &length) == 0 && length == -err::kInval);
  CHECK(query_one(d, user, 7, 16, 0, &length) == 0 && length == 0);
  const u::I915QueryGucSubmissionVersion v = user.get<u::I915QueryGucSubmissionVersion>(kData);
  CHECK(v.branch == 0 && v.major == 1 && v.minor == 13 && v.patch == 2);
  CHECK(query_one(d, user, 7, 16, 0, &length) == 0 && length == -err::kInval);   // not zero any more
  // Performance configurations: no metric sets (ENODEV) for the three sub-queries; another subtype EINVAL.
  for (uint32_t sub = 1; sub <= 3; ++sub) CHECK(query_one(f, user, 3, 0, sub, &length) == 0 && length == -err::kNoDev);
  CHECK(query_one(f, user, 3, 0, 0, &length) == 0 && length == -err::kInval);
  CHECK(query_one(f, user, 3, 0, 4, &length) == 0 && length == -err::kInval);
  // Unknown query ids: EINVAL in the item.
  for (uint64_t id : {8ull, 9ull, 0x100ull, ~0ull}) CHECK(query_one(f, user, id, 0, 0, &length) == 0 && length == -err::kInval);
}

void test_query_call() {
  const I915DeviceFacts f = skylake_facts();
  FakeIntelMemUser user;
  fresh(user);
  u::I915Query q{};
  q.items_ptr = kArgs;
  // flags: EINVAL. No items: 0.
  q.flags = 1;
  CHECK(i915_query(f, {}, q, user) == -err::kInval);
  q.flags = 0;
  CHECK(i915_query(f, {}, q, user) == 0);
  // Three items: topology, engines, then query id 0, which fails the call after the first two were answered.
  u::I915QueryItem items[3] = {};
  items[0].query_id = 1;
  items[1].query_id = 2;
  items[2].query_id = 0;
  for (int i = 0; i < 3; ++i) user.put(kArgs + 24 * i, items[i]);
  q.num_items = 3;
  CHECK(i915_query(f, {}, q, user) == -err::kInval);
  CHECK(user.get<u::I915QueryItem>(kArgs).length == 22 && user.get<u::I915QueryItem>(kArgs + 24).length == 16 + 5 * 56);
  // An unreadable item: EFAULT (items_ptr outside the mapping, or the array running past it).
  q.num_items = 1;
  q.items_ptr = 0x7000000;
  CHECK(i915_query(f, {}, q, user) == -err::kFault);
  q.items_ptr = kArgs + 0x1000 - 8;
  CHECK(i915_query(f, {}, q, user) == -err::kFault);
  q.items_ptr = ~uint64_t{0} - 16;
  CHECK(i915_query(f, {}, q, user) == -err::kFault);
  // A length that must be written back to a read-only array: EFAULT. The same answer as already there: no write, 0.
  q.items_ptr = kArgs;
  items[0].length = 0;
  user.put(kArgs, items[0]);
  user.set_writable(kArgs, false);
  CHECK(i915_query(f, {}, q, user) == -err::kFault);
  user.set_writable(kArgs, true);
  items[0].length = 22;
  user.put(kArgs, items[0]);
  std::vector<uint8_t> zero(0x100, 0);
  user.poke(kData, zero.data(), zero.size());
  items[0].data_ptr = kData;
  user.put(kArgs, items[0]);
  user.set_writable(kArgs, false);
  CHECK(i915_query(f, {}, q, user) == 0);
  user.set_writable(kArgs, true);
  // Every access failing in turn: the call returns 0 or EFAULT, and never anything else.
  for (int64_t n = 0; n < 12; ++n) {
    user.poke(kData, zero.data(), zero.size());
    items[0].length = 22;
    items[1].query_id = 2;
    items[1].length = 16 + 5 * 56;
    items[1].data_ptr = kData + 0x800;
    user.put(kArgs, items[0]);
    user.put(kArgs + 24, items[1]);
    std::vector<uint8_t> zero2(0x200, 0);
    user.poke(kData + 0x800, zero2.data(), zero2.size());
    q.num_items = 2;
    user.fail_after(n);
    const int32_t r = i915_query(f, {}, q, user);
    user.fail_after(-1);
    CHECK(r == 0 || r == -err::kFault);
    const int32_t l0 = user.get<u::I915QueryItem>(kArgs).length, l1 = user.get<u::I915QueryItem>(kArgs + 24).length;
    CHECK(l0 == 22 || l0 == -err::kFault);
    CHECK(l1 == 16 + 5 * 56 || l1 == -err::kFault);
  }
}

// Every single-bit flip of an item (query id, length, flags, data pointer) for each query: the handler must answer with a length or a
// documented error, and never touch memory outside the mapped buffers (ASan watches the fake's vectors).
void test_item_flips() {
  I915DeviceFacts d = dg2_facts();
  const uint8_t blob[] = {9, 9, 9, 9};
  d.hwconfig = ConstByteView(blob, sizeof(blob));
  for (uint64_t id = 1; id <= 7; ++id) {
    for (uint32_t bit = 0; bit < 24 * 8; ++bit) {
      FakeIntelMemUser user;
      fresh(user);
      u::I915QueryItem item{};
      item.query_id = id;
      item.length = 0x400;
      item.data_ptr = kData;
      uint8_t raw[24];
      memcpy(raw, &item, sizeof(raw));
      raw[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      user.poke(kArgs, raw, sizeof(raw));
      u::I915Query q{};
      q.num_items = 1;
      q.items_ptr = kArgs;
      const int32_t r = i915_query(d, {}, q, user);
      CHECK(r == 0 || r == -err::kInval);
      const int32_t l = user.get<u::I915QueryItem>(kArgs).length;
      CHECK(l >= 0 || l == -err::kInval || l == -err::kNoDev || l == -err::kFault);
    }
  }
}

void test_reg_read() {
  using drivertest::IntelMemRig;
  // Skylake: the 64-bit form is one 8-byte read with the render well held.
  {
    IntelMemRig rig(Platform::Skylake);
    const I915DeviceFacts f = make_i915_facts(rig.device, 0x1912);
    rig.gt.regs.define(0x2358).width(8);
    rig.gt.regs.poke(0x2358, 0x0000'0012'3456'789Aull);
    u::I915RegRead arg{};
    arg.offset = 0x2358;
    CHECK(i915_reg_read(f, rig.uncore, &arg) == 0 && arg.val == 0x0000'0012'3456'789Aull);
    CHECK(rig.gt.regs.read_count(0x2358) == 1);
    CHECK(rig.gt.regs.violations().empty());
    // Bad offsets: the upper half, other flag bits, other registers.
    for (uint64_t off : {0x235cull, 0x235aull, 0x235bull, 0x2350ull, 0x2359ull + 0x100000000ull, 0ull, 0x12358ull}) {
      arg.offset = off;
      arg.val = 77;
      CHECK(i915_reg_read(f, rig.uncore, &arg) == -err::kInval && arg.val == 77);
    }
  }
  // Bit 0: two 32-bit halves, upper first.
  {
    IntelMemRig rig(Platform::Skylake);
    const I915DeviceFacts f = make_i915_facts(rig.device, 0x1912);
    rig.gt.regs.poke(0x2358, 0x89abcdef);
    rig.gt.regs.poke(0x235c, 0x00000042);
    u::I915RegRead arg{};
    arg.offset = 0x2359;
    CHECK(i915_reg_read(f, rig.uncore, &arg) == 0 && arg.val == 0x0000'0042'89ab'cdefull);
    const auto acc = rig.gt.regs.accesses();
    std::vector<uint64_t> reads;
    for (const auto& a : acc)
      if (!a.write && (a.offset == 0x2358 || a.offset == 0x235c)) reads.push_back(a.offset);
    CHECK((reads == std::vector<uint64_t>{0x235c, 0x2358, 0x235c}));
  }
  // Ironlake: the dummy write first (6.3); gen 4 to 12 only (i830, Lunar Lake EINVAL; Meteor Lake is gen 12).
  {
    IntelMemRig rig(Platform::Ironlake);
    const I915DeviceFacts f = make_i915_facts(rig.device, 0x0046);
    rig.gt.regs.define(0x2358).width(8);
    rig.gt.regs.poke(0x2358, 5);
    u::I915RegRead arg{};
    arg.offset = 0x2358;
    CHECK(i915_reg_read(f, rig.uncore, &arg) == 0 && arg.val == 5);
    const auto acc = rig.gt.regs.accesses();
    CHECK(acc.size() >= 2 && acc[acc.size() - 2].write && acc[acc.size() - 2].offset == IntelMemUncore::kIronlakeWake &&
          acc.back().offset == 0x2358);
  }
  for (Platform p : {Platform::I830, Platform::I945G, Platform::LunarLake, Platform::Battlemage}) {
    IntelMemRig rig(p);
    const I915DeviceFacts f = make_i915_facts(rig.device, 1);
    u::I915RegRead arg{};
    arg.offset = 0x2358;
    CHECK(i915_reg_read(f, rig.uncore, &arg) == -err::kInval);
  }
  {
    IntelMemRig rig(Platform::MeteorLake);
    const I915DeviceFacts f = make_i915_facts(rig.device, 0x7d55);
    rig.gt.regs.define(0x2358).width(8);
    u::I915RegRead arg{};
    arg.offset = 0x2358;
    CHECK(i915_reg_read(f, rig.uncore, &arg) == 0);
  }
  // A well that never wakes: EIO, nothing read.
  {
    IntelMemRig rig(Platform::Skylake);
    const I915DeviceFacts f = make_i915_facts(rig.device, 0x1912);
    for (uint32_t i = 0; i < kDomainCount; ++i) {
      ForcewakeRegisters r;
      if (rig.fw.registers_of(static_cast<Domain>(i), &r)) rig.gt.well(r.request).mode = drivertest::FakeIntelMemGt::Mode::Never;
    }
    u::I915RegRead arg{};
    arg.offset = 0x2358;
    CHECK(i915_reg_read(f, rig.uncore, &arg) == -err::kIo && rig.gt.regs.read_count(0x2358) == 0);
    arg.offset = 0x2359;
    CHECK(i915_reg_read(f, rig.uncore, &arg) == -err::kIo);
  }
}

// Several threads query and read parameters of one set of facts at once, each with its own user memory.
void test_threads() {
  const I915DeviceFacts f = dg2_facts();
  std::vector<std::thread> threads;
  int failures = 0;
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&f, &failures, t] {
      FakeIntelMemUser user;
      fresh(user);
      for (int i = 0; i < 300; ++i) {
        int32_t length = 0;
        std::vector<uint8_t> zero(0x400, 0);
        user.poke(kData, zero.data(), zero.size());
        const uint64_t id = 1 + static_cast<uint64_t>((i + t) % 3);   // topology, engines, (3: perf config)
        const int32_t r = query_one(f, user, id, 0x400, id == 3 ? 1u : 0u, &length);
        int32_t v = 0;
        const bool ok = r == 0 && (id == 1 ? length == 85 : id == 2 ? length == 16 + 3 * 56 : length == -err::kNoDev) &&
                        i915_getparam_value(f, {}, 4, &v) == 0 && v == 0x56a0;
        if (!ok) __atomic_fetch_add(&failures, 1, __ATOMIC_RELAXED);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(failures == 0);
}

}  // namespace

int main() {
  test_extensions();
  test_facts();
  test_getparam();
  test_query_topology();
  test_query_engines_regions();
  test_query_others();
  test_query_call();
  test_item_flips();
  test_reg_read();
  test_threads();
  if (g_failed) {
    printf("IntelMemI915InfoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemI915InfoTest: all passed\n");
  return 0;
}
