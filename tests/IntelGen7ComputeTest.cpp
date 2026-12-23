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

// IntelGen7Compute against section 11 ("Compute") and the GPGPU layouts of the Commands companion: the plan (threads, execution
// mask, CURBE, the scratch field of each chip, shared local memory), the interface descriptor of each generation, the exact command
// stream of a direct and an indirect dispatch, the MI_PREDICATE sequence run on a small command-streamer model for every
// combination of zero and non-zero group counts, and every rejection with nothing written.
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Compute.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kScratch = 0x00100080;

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

ComputeKernel kernel(uint32_t lx, uint32_t ly, uint32_t lz, uint32_t simd) {
  ComputeKernel k;
  k.local_x = lx;
  k.local_y = ly;
  k.local_z = lz;
  k.simd = simd;
  return k;
}

void test_plan() {
  const Gen7Variant ivb = variant(0x0162), hsw = variant(0x0412), ivb1 = variant(0x0152), byt = variant(0x0f31), hsw3 = variant(0x0d22);
  ComputePlan p;
  ComputeKernel k = kernel(8, 8, 1, 16);
  k.per_thread_constant_regs = 2;
  CHECK(plan_compute(ivb, k, &p) == MemStatus::Ok);
  CHECK(p.threads == 4 && p.right_mask == 0xffff && p.curbe_regs == 8 && p.vfe_curbe_regs == 8 && p.curbe_bytes == 256 && p.simd_field == 1);
  // Haswell: 100 invocations SIMD8 = 13 threads, the last with 4 channels; cross-thread 3 + 13 x 1 = 16 GRFs.
  k = kernel(100, 1, 1, 8);
  k.per_thread_constant_regs = 1;
  k.cross_thread_constant_regs = 3;
  CHECK(plan_compute(hsw, k, &p) == MemStatus::Ok);
  CHECK(p.threads == 13 && p.right_mask == 0xf && p.curbe_regs == 16 && p.curbe_bytes == 512 && p.simd_field == 0);
  // An odd CURBE size is rounded to an even allocation and to 64 bytes for the load.
  k.cross_thread_constant_regs = 2;
  CHECK(plan_compute(hsw, k, &p) == MemStatus::Ok && p.curbe_regs == 15 && p.vfe_curbe_regs == 16 && p.curbe_bytes == 512);
  // Cross-thread constants exist only on Haswell.
  CHECK(plan_compute(ivb, k, &p) == MemStatus::Unsupported);
  // SIMD32: 33 invocations = 2 threads, last mask 1; a full SIMD32 thread is all ones.
  CHECK(plan_compute(ivb, kernel(33, 1, 1, 32), &p) == MemStatus::Ok && p.threads == 2 && p.right_mask == 1 && p.simd_field == 2);
  CHECK(plan_compute(ivb, kernel(64, 1, 1, 32), &p) == MemStatus::Ok && p.right_mask == 0xffffffffu);
  // Group limits: the subslice's compute threads (Ivy Bridge GT1 36, Bay Trail 32) and the walker's 64.
  CHECK(plan_compute(ivb1, kernel(36 * 16, 1, 1, 16), &p) == MemStatus::Ok && p.threads == 36);
  CHECK(plan_compute(ivb1, kernel(36 * 16 + 1, 1, 1, 16), &p) == MemStatus::BadArgument);
  CHECK(plan_compute(byt, kernel(33 * 8, 1, 1, 8), &p) == MemStatus::BadArgument);
  CHECK(plan_compute(hsw3, kernel(64 * 8, 1, 1, 8), &p) == MemStatus::Ok && p.threads == 64);
  CHECK(plan_compute(hsw3, kernel(65 * 8, 1, 1, 8), &p) == MemStatus::BadArgument);
  CHECK(plan_compute(ivb, kernel(0, 1, 1, 16), &p) == MemStatus::BadArgument);
  CHECK(plan_compute(ivb, kernel(4, 1, 1, 4), &p) == MemStatus::BadArgument);
  CHECK(plan_compute(ivb, kernel(0xffffffffu, 0xffffffffu, 2, 16), &p) == MemStatus::BadArgument);

  // Scratch (section 11): Ivy Bridge / Bay Trail KiB - 1, up to 12 KiB; Haswell log2 - 11, 2 KiB to 2 MiB.
  struct ScratchCase { const Gen7Variant* v; uint32_t bytes; MemStatus st; uint32_t field; };
  const ScratchCase cases[] = {{&ivb, 1, MemStatus::Ok, 0},         {&ivb, 1024, MemStatus::Ok, 0},        {&ivb, 3000, MemStatus::Ok, 2},
                               {&byt, 12288, MemStatus::Ok, 11},    {&ivb, 12289, MemStatus::BadArgument, 0},
                               {&hsw, 1, MemStatus::Ok, 0},         {&hsw, 2048, MemStatus::Ok, 0},        {&hsw, 3000, MemStatus::Ok, 1},
                               {&hsw, 2u << 20, MemStatus::Ok, 10}, {&hsw, (2u << 20) + 1, MemStatus::BadArgument, 0}};
  for (const ScratchCase& c : cases) {
    k = kernel(16, 1, 1, 16);
    k.scratch_bytes = c.bytes;
    k.scratch_base = 0x400;
    p = ComputePlan{};
    CHECK(plan_compute(*c.v, k, &p) == c.st);
    if (c.st == MemStatus::Ok) CHECK(p.scratch_field == c.field);
  }
  k = kernel(16, 1, 1, 16);
  k.scratch_bytes = 1024;
  k.scratch_base = 0x401;
  CHECK(plan_compute(ivb, k, &p) == MemStatus::BadArgument);

  // Shared local memory: powers of two from 4 KiB in 4 KiB units.
  const uint32_t slm[][2] = {{0, 0}, {1, 1}, {4096, 1}, {4097, 2}, {5000, 2}, {16384, 4}, {40000, 16}, {65536, 16}};
  for (const auto& s : slm) {
    k = kernel(16, 1, 1, 16);
    k.slm_bytes = s[0];
    CHECK(plan_compute(ivb, k, &p) == MemStatus::Ok && p.slm_field == s[1]);
  }
  k.slm_bytes = 65537;
  CHECK(plan_compute(ivb, k, &p) == MemStatus::BadArgument);
}

void test_descriptor() {
  const Gen7Variant ivb = variant(0x0162), hsw = variant(0x0412);
  ComputeKernel k = kernel(64, 1, 1, 16);
  k.kernel_offset = 0x1000;
  k.sampler_state_offset = 0x40;
  k.sampler_count = 5;
  k.binding_table_offset = 0x200;
  k.binding_table_entries = 40;
  k.per_thread_constant_regs = 2;
  k.slm_bytes = 8192;
  k.barrier = true;
  ComputePlan p;
  CHECK(plan_compute(ivb, k, &p) == MemStatus::Ok);
  uint32_t d[8];
  CHECK(encode_interface_descriptor(ivb, k, p, ArrayView<uint32_t>(d, 8)) == MemStatus::Ok);
  const uint32_t want[8] = {0x1000, 0, (2u << 2) | 0x40, 31u | 0x200, 2u << 16, 4u | (2u << 16) | (1u << 21), 0, 0};
  CHECK(memcmp(d, want, sizeof want) == 0);
  // Haswell: cross-thread length in DW6.
  k.cross_thread_constant_regs = 3;
  CHECK(plan_compute(hsw, k, &p) == MemStatus::Ok);
  CHECK(encode_interface_descriptor(hsw, k, p, ArrayView<uint32_t>(d, 8)) == MemStatus::Ok && d[6] == 3 && d[5] == (4u | (2u << 16) | (1u << 21)));
  // Rejections: alignment, sampler count, binding table above 64 KiB, short output.
  ComputeKernel bad = k;
  bad.kernel_offset = 0x1020;
  CHECK(encode_interface_descriptor(hsw, bad, p, ArrayView<uint32_t>(d, 8)) == MemStatus::BadArgument);
  bad = k;
  bad.sampler_state_offset = 0x44;
  CHECK(encode_interface_descriptor(hsw, bad, p, ArrayView<uint32_t>(d, 8)) == MemStatus::BadArgument);
  bad = k;
  bad.sampler_count = 17;
  CHECK(encode_interface_descriptor(hsw, bad, p, ArrayView<uint32_t>(d, 8)) == MemStatus::BadArgument);
  bad = k;
  bad.binding_table_offset = 0x10000;
  CHECK(encode_interface_descriptor(hsw, bad, p, ArrayView<uint32_t>(d, 8)) == MemStatus::BadArgument);
  CHECK(encode_interface_descriptor(hsw, k, p, ArrayView<uint32_t>(d, 7)) == MemStatus::NoSpace);
  // Sampler groups of four.
  const uint32_t groups[][2] = {{0, 0}, {1, 1}, {4, 1}, {5, 2}, {12, 3}, {13, 4}, {16, 4}};
  for (const auto& g : groups) {
    k.sampler_count = g[0];
    CHECK(encode_interface_descriptor(hsw, k, p, ArrayView<uint32_t>(d, 8)) == MemStatus::Ok && ((d[2] >> 2) & 7) == g[1]);
  }
}

uint32_t pipe_control_dwords(const Gen7Variant& v, const IntelGen7PipeControl& stream) {
  PipeControlRequest r;
  r.flags = pc::kCsStall;
  PipeControlCommand cmds[IntelGen7PipeControl::kMaxCommands];
  uint32_t n = 0;
  (void)v;
  return stream.plan(r, cmds, &n) == MemStatus::Ok ? n * pc::kDwords : 0;
}

void test_direct() {
  const Gen7Variant ivb = variant(0x0162);
  ComputeKernel k = kernel(8, 8, 1, 16);
  k.per_thread_constant_regs = 2;
  ComputePlan p;
  CHECK(plan_compute(ivb, k, &p) == MemStatus::Ok);
  ComputeDispatch dsp;
  dsp.interface_descriptor_offset = 0x1c0;
  dsp.curbe_offset = 0x400;
  dsp.groups_x = 10;
  dsp.groups_y = 20;
  dsp.groups_z = 3;
  std::vector<uint32_t> space(256, 0xdeadbeef);
  IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), 256));
  IntelGen7PipeControl stream(ivb, kScratch);
  const uint32_t pcd = pipe_control_dwords(ivb, stream);
  CHECK(pcd >= 4);
  CHECK(emit_compute(w, stream, ivb, k, p, dsp) == MemStatus::Ok);
  CHECK(w.count() == compute_dwords(p, dsp, pcd) && w.count() == pcd + 8 + 4 + 4 + 11);
  // The CS stall comes first.
  CHECK((space[0] >> 16) == 0x7a00 && (space[pcd - 3] & pc::kCsStall) != 0);
  const uint32_t* s = &space[pcd];
  // MEDIA_VFE_STATE: no scratch; 64 threads - 1, reset gateway timer, bypass gateway, GPGPU mode; CURBE 8 GRFs.
  const uint32_t vfe[8] = {0x70000006u, 0, (63u << 16) | (1u << 7) | (1u << 6) | (1u << 2), 0, 8, 0, 0, 0};
  CHECK(memcmp(s, vfe, sizeof vfe) == 0);
  const uint32_t curbe[4] = {0x70010002u, 0, 256, 0x400};
  CHECK(memcmp(s + 8, curbe, sizeof curbe) == 0);
  const uint32_t idl[4] = {0x70020002u, 0, 32, 0x1c0};
  CHECK(memcmp(s + 12, idl, sizeof idl) == 0);
  const uint32_t walker[11] = {0x71050009u, 0, (1u << 30) | 3u, 0, 10, 0, 20, 0, 3, 0xffff, 0xffffffffu};
  CHECK(memcmp(s + 16, walker, sizeof walker) == 0);

  // Haswell GT3 with scratch: 70 x 4 subslices - 1 threads, the scratch field and base.
  const Gen7Variant hsw3 = variant(0x0d22);
  k = kernel(16, 1, 1, 8);
  k.scratch_bytes = 8192;
  k.scratch_base = 0x00123400;
  CHECK(plan_compute(hsw3, k, &p) == MemStatus::Ok && p.curbe_regs == 0);
  IntelMemCommandWriter w2(ArrayView<uint32_t>(space.data(), 256));
  IntelGen7PipeControl stream2(hsw3, kScratch);
  const uint32_t pcd2 = pipe_control_dwords(hsw3, stream2);
  CHECK(emit_compute(w2, stream2, hsw3, k, p, dsp) == MemStatus::Ok);
  CHECK(w2.count() == pcd2 + 8 + 4 + 11);   // no constants: no MEDIA_CURBE_LOAD
  CHECK(space[pcd2 + 1] == ((0x00123400u >> 10) << 10 | 2u) && (space[pcd2 + 2] >> 16) == 279 && space[pcd2 + 4] == 0);
  CHECK(space[pcd2 + 8] == 0x70020002u && space[pcd2 + 12] == 0x71050009u && space[pcd2 + 14] == 1u && space[pcd2 + 21] == 0xffu);
}

// A model of the command streamer's MI_LOAD_REGISTER_IMM / _MEM and MI_PREDICATE (as their field names describe them:
// LOADINV loads the inverse of the comparison, the combine operation joins it with the predicate).
struct PredicateModel {
  std::map<uint32_t, uint32_t> regs;
  std::map<uint32_t, uint32_t> memory;
  bool predicate = false;
  bool walker_ran = false;
  uint32_t errors = 0;
  uint64_t reg64(uint32_t r) { return uint64_t(regs[r]) | (uint64_t(regs[r + 4]) << 32); }
  void run(const uint32_t* d, uint64_t n) {
    uint64_t i = 0;
    while (i < n) {
      const uint32_t h = d[i];
      if ((h >> 16) == 0x7a00) { i += 4; continue; }                   // PIPE_CONTROL
      if ((h >> 16) == 0x7000 || (h >> 16) == 0x7001 || (h >> 16) == 0x7002) { i += (h & 0xffff) + 2; continue; }
      if ((h & 0xff800000u) == 0x11000000u) {                          // MI_LOAD_REGISTER_IMM
        const uint32_t pairs = ((h & 0xff) + 1) / 2;
        for (uint32_t p = 0; p < pairs; ++p) regs[d[i + 1 + 2 * p]] = d[i + 2 + 2 * p];
        i += 1 + 2 * pairs;
        continue;
      }
      if ((h & 0xff800000u) == 0x14800000u) {                          // MI_LOAD_REGISTER_MEM
        regs[d[i + 1]] = memory[d[i + 2]];
        i += 3;
        continue;
      }
      if ((h & 0xffffff00u) == 0x06000000u) {                          // MI_PREDICATE
        const bool cmp = (h & 3) == 2 ? reg64(kMiPredicateSrc0) == reg64(kMiPredicateSrc1) : (h & 3) == 0;
        const uint32_t load = (h >> 6) & 3, combine = (h >> 3) & 3;
        const bool v = load == 3 ? !cmp : cmp;
        predicate = combine == 0 ? v : combine == 1 ? (predicate && v) : combine == 2 ? (predicate || v) : (predicate != v);
        ++i;
        continue;
      }
      if ((h & 0xffff0000u) == 0x71050000u) {                          // GPGPU_WALKER
        const bool predicated = (h & (1u << 8)) != 0;
        walker_ran = !predicated || predicate;
        i += 11;
        continue;
      }
      ++errors;
      return;
    }
  }
};

void test_indirect() {
  const Gen7Variant hsw = variant(0x0412);
  ComputeKernel k = kernel(32, 1, 1, 16);
  ComputePlan p;
  CHECK(plan_compute(hsw, k, &p) == MemStatus::Ok);
  ComputeDispatch dsp;
  dsp.interface_descriptor_offset = 0x80;
  dsp.indirect = true;
  dsp.indirect_address = 0x00200010;
  dsp.indirect_ggtt = false;
  std::vector<uint32_t> space(256, 0);
  IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), 256));
  IntelGen7PipeControl stream(hsw, kScratch);
  const uint32_t pcd = pipe_control_dwords(hsw, stream);
  CHECK(emit_compute(w, stream, hsw, k, p, dsp) == MemStatus::Ok);
  CHECK(w.count() == compute_dwords(p, dsp, pcd) && w.count() == pcd + 8 + 4 + 9 + 7 + 12 + 11);
  const uint32_t* s = &space[pcd + 12];
  const uint32_t want[] = {0x14800001u, 0x2500, 0x00200010u, 0x14800001u, 0x2504, 0x00200014u, 0x14800001u, 0x2508, 0x00200018u,
                           0x11000005u, 0x2404, 0, 0x2408, 0, 0x240c, 0,
                           0x14800001u, 0x2400, 0x00200010u, 0x060000c2u,
                           0x14800001u, 0x2400, 0x00200014u, 0x060000cau,
                           0x14800001u, 0x2400, 0x00200018u, 0x060000cau,
                           0x71050509u, 0, (1u << 30) | 1u, 0, 0, 0, 0, 0, 0, 0xffffu, 0xffffffffu};
  CHECK(memcmp(s, want, sizeof want) == 0);
  // GGTT form of the loads.
  dsp.indirect_ggtt = true;
  IntelMemCommandWriter wg(ArrayView<uint32_t>(space.data(), 256));
  CHECK(emit_compute(wg, stream, hsw, k, p, dsp) == MemStatus::Ok && space[pcd + 12] == (0x14800001u | (1u << 22)));
  dsp.indirect_ggtt = false;
  IntelMemCommandWriter w3(ArrayView<uint32_t>(space.data(), 256));
  CHECK(emit_compute(w3, stream, hsw, k, p, dsp) == MemStatus::Ok);

  // The walker runs exactly when every count is non-zero, whatever SRC0 / SRC1 held before.
  const uint32_t values[] = {0, 1, 7, 0xffffffffu};
  for (uint32_t x : values)
    for (uint32_t y : values)
      for (uint32_t z : values) {
        PredicateModel m;
        m.regs[kMiPredicateSrc0 + 4] = 0x55;
        m.regs[kMiPredicateSrc1] = 0x1234;
        m.predicate = true;
        m.memory[0x00200010] = x;
        m.memory[0x00200014] = y;
        m.memory[0x00200018] = z;
        m.run(space.data(), w3.count());
        CHECK(m.errors == 0 && m.walker_ran == (x != 0 && y != 0 && z != 0));
        CHECK(m.regs[kGpgpuDispatchDimX] == x && m.regs[kGpgpuDispatchDimY] == y && m.regs[kGpgpuDispatchDimZ] == z);
      }
}

void test_failures() {
  const Gen7Variant ivb = variant(0x0162);
  ComputeKernel k = kernel(16, 1, 1, 16);
  k.per_thread_constant_regs = 1;
  ComputePlan p;
  CHECK(plan_compute(ivb, k, &p) == MemStatus::Ok);
  ComputeDispatch dsp;
  dsp.interface_descriptor_offset = 0x40;
  dsp.curbe_offset = 0x80;
  std::vector<uint32_t> space(64, 0);
  IntelGen7PipeControl stream(ivb, kScratch);
  const uint32_t pcd = pipe_control_dwords(ivb, stream);
  // One dword short: nothing written, the PIPE_CONTROL count unchanged.
  const uint32_t need = compute_dwords(p, dsp, pcd);
  IntelMemCommandWriter small(ArrayView<uint32_t>(space.data(), need - 1));
  const uint32_t before = stream.since_cs_stall();
  CHECK(emit_compute(small, stream, ivb, k, p, dsp) == MemStatus::NoSpace && small.count() == 0 && small.ok() && stream.since_cs_stall() == before);
  IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), 64));
  ComputeDispatch bad = dsp;
  bad.interface_descriptor_offset = 0x20;
  CHECK(emit_compute(w, stream, ivb, k, p, bad) == MemStatus::BadArgument);
  bad = dsp;
  bad.curbe_offset = 0x90;
  CHECK(emit_compute(w, stream, ivb, k, p, bad) == MemStatus::BadArgument);
  bad = dsp;
  bad.indirect = true;
  bad.indirect_address = 0x1002;
  CHECK(emit_compute(w, stream, ivb, k, p, bad) == MemStatus::BadArgument);
  bad.indirect_address = 0xfffffff8u;
  CHECK(emit_compute(w, stream, ivb, k, p, bad) == MemStatus::BadArgument);
  CHECK(emit_compute(w, stream, ivb, k, ComputePlan{}, dsp) == MemStatus::BadArgument);
  // A direct dispatch of no groups writes nothing.
  bad = dsp;
  bad.groups_y = 0;
  CHECK(emit_compute(w, stream, ivb, k, p, bad) == MemStatus::Ok);
  CHECK(w.count() == 0);
}

}  // namespace

int main() {
  test_plan();
  test_descriptor();
  test_direct();
  test_indirect();
  test_failures();
  if (g_failed != 0) {
    printf("IntelGen7ComputeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7ComputeTest: all passed\n");
  return 0;
}
