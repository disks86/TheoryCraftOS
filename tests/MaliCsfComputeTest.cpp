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

// The compute dispatch encoder of the Mali CSF GPUs (MaliValhallCsf/MaliCsfCompute) against docs/Hardware/Arm/MaliValhallCsf.md 11 and the
// Descriptors and Commands companions: the storage sizes (TLS and WLS of MaliValhallJm.md 11.10), then a dispatch on v10, v12 and v14 decoded by
// an interpreter written here from the document's literal encodings (MOVE48 = 1, MOVE32 = 2, RUN_COMPUTE = 4, the COMPUTE staging registers r0..r39),
// following every pointer into the arena and checking the descriptors word by word; every arena size up to the needed one (OutOfMemory, nothing
// out of bounds) and every refused dispatch.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfCompute.hpp"

using namespace hardware;
using namespace hardware::mali_csf;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kArenaVa = 0x0000'0040'0010'0000ull;

GpuInfo g610() {
  GpuInfo info;
  info.shader_present = 0x50005;   // cores 0, 2, 16, 18: core ID range 19
  info.thread_max_threads = 2048;
  info.thread_max_workgroup_size = 1024;
  info.thread_tls_alloc = 0;
  info.thread_features = 0x1000'0000u | 0x10000u;   // max task queue 16
  return info;
}

void test_storage() {
  const GpuInfo info = g610();
  CHECK(core_id_range(0x50005) == 19 && core_id_range(1) == 1 && core_id_range(0) == 0);
  ComputeProgram p;
  p.workgroup[0] = 64;
  const uint32_t groups[3] = {10, 1, 1};
  ComputeStorage s;
  CHECK(compute_storage(info, p, groups, &s) == Status::Ok && s.tls_bytes == 0 && s.wls_bytes == 0 && s.wls_instances == kNoWorkgroupMemory);
  // Stack of 100 bytes: rounded to 112, next power of two 128 = 8 units of 16, field log2(8) = 3; THREAD_TLS_ALLOC 0 -> THREAD_MAX_THREADS.
  p.stack_bytes = 100;
  CHECK(compute_storage(info, p, groups, &s) == Status::Ok && s.tls_size_field == 3 && s.tls_bytes == 128ull * 2048 * 19);
  GpuInfo alloc = info;
  alloc.thread_tls_alloc = 512;
  CHECK(compute_storage(alloc, p, groups, &s) == Status::Ok && s.tls_bytes == 128ull * 512 * 19);
  p.stack_bytes = 16;
  CHECK(compute_storage(info, p, groups, &s) == Status::Ok && s.tls_size_field == 0 && s.tls_bytes == 16ull * 2048 * 19);
  // Workgroup memory of 100 bytes: 128 per instance; threads per task = 2048 / 16 = 128, groups per task = 128 / 64 = 2, by core 2 * 16 = 32,
  // by groups next_pow2(10) = 16: 16 instances.
  p.stack_bytes = 0;
  p.shared_bytes = 100;
  CHECK(compute_storage(info, p, groups, &s) == Status::Ok && s.wls_size == 128 && s.wls_instances == 16 && s.wls_bytes == 16ull * 128 * 19);
  const uint32_t many[3] = {1000, 1000, 1};
  CHECK(compute_storage(info, p, many, &s) == Status::Ok && s.wls_instances == 32);
  p.shared_bytes = 5000;
  CHECK(compute_storage(info, p, groups, &s) == Status::Ok && s.wls_size == 8192);
  // Refusals.
  ComputeProgram bad = p;
  bad.workgroup[1] = 0;
  CHECK(compute_storage(info, bad, groups, &s) == Status::InvalidArgument);
  bad = p;
  bad.workgroup[0] = 1025;
  CHECK(compute_storage(info, bad, groups, &s) == Status::InvalidArgument);
  bad = p;
  bad.workgroup[0] = 64;
  bad.workgroup[1] = 32;   // 2048 threads > 1024
  CHECK(compute_storage(info, bad, groups, &s) == Status::InvalidArgument);
  GpuInfo no_cores = info;
  no_cores.shader_present = 0;
  CHECK(compute_storage(no_cores, p, groups, &s) == Status::InvalidArgument);
  GpuInfo no_threads = info;
  no_threads.thread_max_threads = 0;
  CHECK(compute_storage(no_threads, p, groups, &s) == Status::InvalidArgument);
}

// An interpreter of the document's encodings for the instructions a dispatch uses.
struct Run {
  uint32_t regs[96] = {};
  uint64_t run_word = 0;
  uint32_t runs = 0;
  bool unknown = false;
  uint64_t reg64(uint32_t r) const { return uint64_t{regs[r]} | uint64_t{regs[r + 1]} << 32; }
};
Run interpret(ArrayView<const uint64_t> words) {
  Run run;
  for (uint64_t w : words) {
    const uint32_t op = static_cast<uint32_t>(w >> 56);
    const uint32_t reg = static_cast<uint32_t>((w >> 48) & 0xFF);
    if (op == 1) {
      run.regs[reg] = static_cast<uint32_t>(w);
      run.regs[reg + 1] = static_cast<uint32_t>((w >> 32) & 0xFFFF);
    } else if (op == 2) {
      run.regs[reg] = static_cast<uint32_t>(w);
    } else if (op == 4) {
      run.run_word = w;
      ++run.runs;
    } else if (op != 0) {
      run.unknown = true;
    }
  }
  return run;
}

struct Arena {
  std::vector<uint8_t> host;
  explicit Arena(uint64_t bytes) : host(bytes, 0xCD) {}
  DescriptorArena view() { return DescriptorArena(ByteView(host.data(), host.size()), kArenaVa); }
  uint32_t word(uint64_t va, uint32_t w) const {
    const uint64_t at = va - kArenaVa + w * 4;
    if (va < kArenaVa || at + 4 > host.size()) return 0xDEADBEEF;
    return uint32_t{host[at]} | uint32_t{host[at + 1]} << 8 | uint32_t{host[at + 2]} << 16 | uint32_t{host[at + 3]} << 24;
  }
  uint64_t word64(uint64_t va, uint32_t w) const { return uint64_t{word(va, w)} | uint64_t{word(va, w + 1)} << 32; }
};

ComputeDispatch dispatch_of(const std::vector<ComputeBuffer>& buffers, const std::vector<uint32_t>& push) {
  ComputeDispatch d;
  d.program.code_va = 0x0000'0040'0000'0080ull;
  d.program.register_allocation = 2;
  d.program.preload_mask = 0x7F80;   // r55..r62 (MaliShaderIsa.md 11.1)
  d.program.workgroup[0] = 8;
  d.program.workgroup[1] = 4;
  d.program.stack_bytes = 32;
  d.program.shared_bytes = 256;
  d.buffers = ArrayView<const ComputeBuffer>(buffers.data(), buffers.size());
  d.push_words = ArrayView<const uint32_t>(push.data(), push.size());
  d.groups[0] = 3;
  d.groups[1] = 5;
  d.groups[2] = 7;
  d.tls_va = 0x0000'0041'0000'0000ull;
  d.wls_va = 0x0000'0042'0000'0000ull;
  return d;
}

void check_dispatch(uint32_t arch) {
  const GpuInfo info = g610();
  const std::vector<ComputeBuffer> buffers = {{0, 0, 0x0000'0050'0000'0000ull, 4096}, {6, 2, 0x0000'0051'0000'1000ull, 0x1'0000'0040ull},
                                              {6, 0, 0x0000'0052'0000'0000ull, 64}};
  const std::vector<uint32_t> push = {1, 2, 3, 4, 5};
  ComputeDispatch d = dispatch_of(buffers, push);
  if (arch == 10) d.buffers = ArrayView<const ComputeBuffer>(buffers.data(), 1);   // v10 has no Size hi: the 4 GiB buffer is refused there
  CsEncoding e;
  CHECK(e.resolve(arch));
  std::vector<uint64_t> words(64);
  CsBuilder b(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  Arena arena(4096);
  DescriptorArena view = arena.view();
  ComputeEncoded out;
  CHECK(encode_compute(info, arch, d, view, b, &out) == Status::Ok);
  CHECK(b.finish());
  const Run run = interpret(b.words());
  CHECK(!run.unknown && run.runs == 1);
  // Staging registers (Commands companion, COMPUTE SR).
  const uint32_t count = arch == 10 ? 4 : 8;   // tables up to 0 (v10) or 6, padded to 4
  CHECK(run.reg64(0) == out.srt_value && (out.srt_value & 63) == count && (out.srt_value & ~uint64_t{63}) == out.resources_va && out.resource_count == count);
  CHECK(run.reg64(8) == out.fau_value && out.fau_value == (out.fau_va | uint64_t{3} << 56));
  CHECK(run.reg64(16) == out.spd_va && run.reg64(24) == out.tsd_va && run.regs[32] == 0);
  CHECK(run.regs[33] == (7u | 3u << 10 | 0u << 20 | 0u << 31));   // 8 x 4 x 1 minus 1; no merging (workgroup memory)
  CHECK(run.regs[34] == 0 && run.regs[35] == 0 && run.regs[36] == 0 && run.regs[37] == 3 && run.regs[38] == 5 && run.regs[39] == 7);
  // RUN_COMPUTE: task increment 1 [13:0], axis Z (2) [15:14], every select 0.
  CHECK((run.run_word & 0x3FFF) == 1 && ((run.run_word >> 14) & 3) == 2 && ((run.run_word >> 40) & 0xFF) == 0);
  // SPD: Shader (8), Compute (1), register allocation 2 at [31:30], preload, binary.
  CHECK(out.spd_va % 32 == 0 && arena.word(out.spd_va, 0) == (8u | 1u << 4 | 2u << 30) && arena.word(out.spd_va, 1) == 0x7F80 &&
        arena.word64(out.spd_va, 2) == d.program.code_va);
  // TSD: TLS size 32 B -> 2 units -> 1; WLS instances: 2048/16 = 128 threads per task, 128/32 = 4 groups per task, 4 * 16 = 64 by core, 105 groups
  // -> 128: 64 -> log2 6; size 256 -> scale 9; Packed address mode (1) at word 3 [31:28].
  CHECK(out.tsd_va % 64 == 0 && arena.word(out.tsd_va, 0) == 1 && arena.word(out.tsd_va, 1) == (6u | 0u << 5 | 9u << 8));
  CHECK((arena.word64(out.tsd_va, 2) & 0xFFFF'FFFF'FFFFull) == d.tls_va && arena.word(out.tsd_va, 3) >> 28 == 1 && arena.word64(out.tsd_va, 4) == d.wls_va);
  // Resource table: entries 0 and 6 used, the others zero; Contains descriptors (word 1 bit 24), size = count x 32.
  const uint64_t entry0 = out.resources_va, entry6 = out.resources_va + 6 * 16;
  CHECK(arena.word(entry0, 1) >> 24 == 1 && arena.word64(entry0, 2) == 32);
  CHECK(arena.word64(out.resources_va + 16, 0) == 0 && arena.word64(out.resources_va + 16, 2) == 0 && arena.word64(out.resources_va + (count - 1) * 16, 2) == 0);
  const uint64_t array0 = arena.word64(entry0, 0) & 0x00FF'FFFF'FFFF'FFFFull;
  CHECK(arena.word(array0, 0) == 0x19 && arena.word(array0, 1) == 4096 && arena.word64(array0, 2) == 0x0000'0050'0000'0000ull);
  if (arch != 10) {
    const uint64_t array6 = arena.word64(entry6, 0) & 0x00FF'FFFF'FFFF'FFFFull;
    CHECK(arena.word64(entry6, 2) == 3 * 32);
    CHECK(arena.word(array6, 0) == 0x19 && arena.word(array6, 1) == 64 && arena.word64(array6, 2) == 0x0000'0052'0000'0000ull);
    CHECK(arena.word(array6 + 32, 0) == 0 && arena.word64(array6 + 32, 2) == 0);   // index 1 unbound: a null descriptor
    CHECK(arena.word(array6 + 64, 0) == 0x19 && arena.word(array6 + 64, 1) == 0x40 && arena.word(array6 + 64, 5) == 1 &&
          arena.word64(array6 + 64, 2) == 0x0000'0051'0000'1000ull);
  }
  // FAU: the five words, padded to three 64-bit slots.
  CHECK(arena.word(out.fau_va, 0) == 1 && arena.word(out.fau_va, 4) == 5 && arena.word(out.fau_va, 5) == 0);

  // Every arena size below what the dispatch takes: OutOfMemory, and never a write outside the arena.
  const uint64_t needed = view.used();
  for (uint64_t size = 0; size < needed; size += 8) {
    Arena small(size);
    DescriptorArena small_view = small.view();
    std::vector<uint64_t> w(64);
    CsBuilder sb(e, ArrayView<uint64_t>(w.data(), w.size()), 96);
    ComputeEncoded o;
    CHECK(encode_compute(info, arch, d, small_view, sb, &o) == Status::OutOfMemory && sb.count() == 0);
  }
}

void test_refusals() {
  const GpuInfo info = g610();
  const std::vector<ComputeBuffer> buffers = {{0, 0, 0x5000'0000, 4096}};
  const std::vector<uint32_t> push = {1};
  CsEncoding e;
  CHECK(e.resolve(10));
  auto attempt = [&](const ComputeDispatch& d, uint32_t arch = 10) {
    std::vector<uint64_t> w(64);
    CsBuilder b(e, ArrayView<uint64_t>(w.data(), w.size()), 96);
    Arena arena(4096);
    DescriptorArena view = arena.view();
    ComputeEncoded out;
    return encode_compute(info, arch, d, view, b, &out);
  };
  CHECK(attempt(dispatch_of(buffers, push)) == Status::Ok);
  ComputeDispatch d = dispatch_of(buffers, push);
  d.program.code_va = 0;
  CHECK(attempt(d) == Status::InvalidArgument);
  d = dispatch_of(buffers, push);
  d.program.code_va = 0x1008;   // not 16-byte aligned
  CHECK(attempt(d) == Status::InvalidArgument);
  d = dispatch_of(buffers, push);
  d.program.register_allocation = 1;
  CHECK(attempt(d) == Status::InvalidArgument);
  d = dispatch_of(buffers, push);
  d.groups[1] = 0;
  CHECK(attempt(d) == Status::InvalidArgument);
  d = dispatch_of(buffers, push);
  d.tls_va = 0;   // a stack without TLS memory
  CHECK(attempt(d) == Status::InvalidArgument);
  d = dispatch_of(buffers, push);
  d.tls_va = 0x1800;
  CHECK(attempt(d) == Status::InvalidArgument);
  d = dispatch_of(buffers, push);
  d.wls_va = 0xFFFF'F000;   // the WLS area would cross 4 GiB
  CHECK(attempt(d) == Status::InvalidArgument);
  const std::vector<ComputeBuffer> table12 = {{12, 0, 0x5000'0000, 64}};
  CHECK(attempt(dispatch_of(table12, push)) == Status::InvalidArgument);
  const std::vector<ComputeBuffer> index256 = {{1, 256, 0x5000'0000, 64}};
  CHECK(attempt(dispatch_of(index256, push)) == Status::InvalidArgument);
  const std::vector<ComputeBuffer> empty = {{1, 0, 0x5000'0000, 0}};
  CHECK(attempt(dispatch_of(empty, push)) == Status::InvalidArgument);
  const std::vector<ComputeBuffer> huge = {{1, 0, 0x5000'0000, uint64_t{1} << 32}};
  CHECK(attempt(dispatch_of(huge, push)) == Status::InvalidArgument);
  const std::vector<uint32_t> too_many(kMaxPushWords + 1, 0);
  CHECK(attempt(dispatch_of(buffers, too_many)) == Status::InvalidArgument);
  // No buffers and no push constants: SRT and FAU are 0.
  ComputeDispatch bare = dispatch_of({}, {});
  bare.buffers = {};
  bare.push_words = {};
  std::vector<uint64_t> w(64);
  CsBuilder b(e, ArrayView<uint64_t>(w.data(), w.size()), 96);
  Arena arena(4096);
  DescriptorArena view = arena.view();
  ComputeEncoded out;
  CHECK(encode_compute(info, 10, bare, view, b, &out) == Status::Ok && out.srt_value == 0 && out.fau_value == 0);
  const Run run = interpret(b.words());
  CHECK(run.reg64(0) == 0 && run.reg64(8) == 0 && run.runs == 1);
  // A stream too small for the registers: Unsupported (the builder says Full).
  std::vector<uint64_t> tiny(4);
  CsBuilder tb(e, ArrayView<uint64_t>(tiny.data(), tiny.size()), 96);
  Arena a2(4096);
  DescriptorArena v2 = a2.view();
  CHECK(encode_compute(info, 10, dispatch_of(buffers, push), v2, tb, &out) == Status::Unsupported && tb.error() == CsError::Full);
}

}  // namespace

int main() {
  test_storage();
  check_dispatch(10);
  check_dispatch(12);
  check_dispatch(14);
  test_refusals();
  if (g_failed) {
    printf("MaliCsfComputeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfComputeTest: all passed\n");
  return 0;
}
