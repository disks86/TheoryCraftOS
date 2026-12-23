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

// Host test of the ir3 register allocator (AdrenoIr3RegAlloc): placements worked out by hand from docs/Hardware/Qualcomm/Ir3ShaderIsa.md
// 5.1 and 5.2 (separate half file on A3xx-A5xx, half registers aliasing the full file on A6xx+, the shared file), fixed registers,
// footprints, the failure paths, out of memory at every allocation, and random programs checked against the independent overlap model
// of AdrenoIr3Registers (ranges_overlap, check_range).

#include <stdio.h>
#include <stdlib.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3RegAlloc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Registers.hpp"

using namespace hardware::adreno_ir3;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const int64_t va = static_cast<int64_t>(a), vb = static_cast<int64_t>(b); if (va != vb) { printf("FAILED line %d: %s = %lld, expected %lld\n", __LINE__, #a, (long long)va, (long long)vb); ++g_failed; } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  int64_t live = 0;
  int64_t fail_after = -1;
  void* allocate(uint64_t size) override {
    if (size == 0 || fail_after == 0) return nullptr;
    if (fail_after > 0) --fail_after;
    ++live;
    return aligned_alloc(64, (size + 63) / 64 * 64);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
  }
};

TestAllocator g_alloc;

ChipInfo gpu(uint32_t id) { return identify_gpu_id(id).value(); }

VirtualRegister vr(uint32_t start, uint32_t end, RegFile file = RegFile::Full, uint8_t width = 1, uint8_t align = 1, uint8_t fixed = kNotFixed) {
  VirtualRegister r;
  r.start = start;
  r.end = end;
  r.file = file;
  r.width = width;
  r.align = align;
  r.fixed = fixed;
  return r;
}

AllocResult run(const ChipInfo& c, const VirtualRegister* regs, uint32_t n, uint8_t* out) {
  return allocate_registers(g_alloc, c, ArrayView<const VirtualRegister>(regs, n), ArrayView<uint8_t>(out, n));
}

bool is_half_file(RegFile f) { return f == RegFile::Half || f == RegFile::SharedHalf; }

// Every pair live at the same time must not overlap in storage, by the model of AdrenoIr3Registers; every placement is a valid range.
bool verify(const ChipInfo& c, const VirtualRegister* regs, uint32_t n, const uint8_t* out) {
  bool ok = true;
  for (uint32_t i = 0; i < n; ++i) {
    const RegisterRange a{out[i], regs[i].width, is_half_file(regs[i].file)};
    if (check_range(c, a) != RangeStatus::Ok) {
      printf("  register %u at 0x%02x width %u: invalid range\n", i, out[i], regs[i].width);
      ok = false;
    }
    const bool shared = regs[i].file == RegFile::Shared || regs[i].file == RegFile::SharedHalf;
    if (shared != (out[i] >= kRegSharedFirst)) ok = false;
    if (regs[i].fixed != kNotFixed && out[i] != regs[i].fixed) ok = false;
    for (uint32_t j = 0; j < i; ++j) {
      if (!(regs[i].start <= regs[j].end && regs[j].start <= regs[i].end)) continue;
      const RegisterRange b{out[j], regs[j].width, is_half_file(regs[j].file)};
      if (ranges_overlap(c, a, b)) {
        printf("  registers %u (0x%02x) and %u (0x%02x) overlap while both live\n", i, out[i], j, out[j]);
        ok = false;
      }
    }
  }
  return ok;
}

void test_basic() {
  const ChipInfo a630 = gpu(630);
  uint8_t out[8] = {};
  {
    // Two values live at different times share r0.x; two live together get r0.x and r0.y.
    const VirtualRegister regs[] = {vr(0, 2), vr(3, 5), vr(4, 6)};
    const AllocResult r = run(a630, regs, 3, out);
    CHECK(r.status == AllocStatus::Ok);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[1], 0);
    CHECK_EQ(out[2], 1);
    CHECK_EQ(r.usage.full_footprint, 1);
    CHECK_EQ(r.usage.half_footprint, 0);
  }
  {
    // A shared position (the end of one, the start of another) is a conflict: an instruction's destination is not its source.
    const VirtualRegister regs[] = {vr(0, 3), vr(3, 4)};
    CHECK(run(a630, regs, 2, out).status == AllocStatus::Ok);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[1], 1);
  }
  {
    // Vectors: a vec4 aligned to 4 after a scalar lands at r1.x; a vec2 aligned to 2 at r0.z.
    const VirtualRegister regs[] = {vr(0, 9), vr(1, 9, RegFile::Full, 4, 4), vr(2, 9, RegFile::Full, 2, 2)};
    const AllocResult r = run(a630, regs, 3, out);
    CHECK(r.status == AllocStatus::Ok);
    CHECK_EQ(out[0], regid(0, 0));
    CHECK_EQ(out[1], regid(1, 0));
    CHECK_EQ(out[2], regid(0, 2));
    CHECK_EQ(r.usage.full_footprint, 2);
  }
  {
    // An unaligned vector may straddle vec4 boundaries.
    const VirtualRegister regs[] = {vr(0, 9, RegFile::Full, 3), vr(0, 9, RegFile::Full, 3)};
    CHECK(run(a630, regs, 2, out).status == AllocStatus::Ok);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[1], 3);
  }
  // Nothing to allocate.
  CHECK(allocate_registers(g_alloc, a630, ArrayView<const VirtualRegister>(), ArrayView<uint8_t>()).status == AllocStatus::Ok);
}

void test_fixed() {
  const ChipInfo a630 = gpu(630);
  uint8_t out[8] = {};
  {
    // The i/j pair fixed at r0.x-r0.y for positions 0-10: a value live at 5 goes to r0.z; one live before the pair's start may use r0.x.
    const VirtualRegister regs[] = {vr(5, 6), vr(2, 10, RegFile::Full, 2, 1, 0), vr(0, 1)};
    const AllocResult r = run(a630, regs, 3, out);
    CHECK(r.status == AllocStatus::Ok);
    CHECK_EQ(out[0], 2);
    CHECK_EQ(out[1], 0);
    CHECK_EQ(out[2], 0);
  }
  {
    // Two fixed registers on the same storage at the same time.
    const VirtualRegister regs[] = {vr(0, 4, RegFile::Full, 2, 1, 0), vr(3, 6, RegFile::Full, 1, 1, 1)};
    const AllocResult r = run(a630, regs, 2, out);
    CHECK(r.status == AllocStatus::Conflict && r.index == 1);
    // At different times they may.
    const VirtualRegister apart[] = {vr(0, 2, RegFile::Full, 2, 1, 0), vr(3, 6, RegFile::Full, 1, 1, 1)};
    CHECK(run(a630, apart, 2, out).status == AllocStatus::Ok);
  }
  {
    // A merged chip: a fixed half hr0.y is the high half of r0.x, so it collides with a fixed full r0.x.
    const VirtualRegister regs[] = {vr(0, 4, RegFile::Full, 1, 1, 0), vr(0, 4, RegFile::Half, 1, 1, 1)};
    CHECK(run(a630, regs, 2, out).status == AllocStatus::Conflict);
    // On A5xx the half file is separate.
    CHECK(run(gpu(530), regs, 2, out).status == AllocStatus::Ok);
  }
  {
    // Bad fixed regids: past the file, misaligned, a shared regid for a GPR.
    const VirtualRegister past[] = {vr(0, 1, RegFile::Full, 4, 1, 0xbe)};
    CHECK(run(a630, past, 1, out).status == AllocStatus::BadRegister);
    const VirtualRegister misaligned[] = {vr(0, 1, RegFile::Full, 4, 4, 2)};
    CHECK(run(a630, misaligned, 1, out).status == AllocStatus::BadRegister);
    const VirtualRegister wrong_file[] = {vr(0, 1, RegFile::Full, 1, 1, 0xc0)};
    CHECK(run(a630, wrong_file, 1, out).status == AllocStatus::BadRegister);
  }
}

void test_half_full() {
  uint8_t out[8] = {};
  {
    // Merged (A6xx): a full r0.x live with a half value: the half cannot use hr0.x or hr0.y (both halves of r0.x) and lands at hr0.z,
    // the low half of r0.y. The half footprint is folded into the full one.
    const ChipInfo a630 = gpu(630);
    const VirtualRegister regs[] = {vr(0, 4), vr(1, 4, RegFile::Half)};
    const AllocResult r = run(a630, regs, 2, out);
    CHECK(r.status == AllocStatus::Ok);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[1], 2);
    CHECK_EQ(r.usage.full_footprint, 1);
    CHECK_EQ(r.usage.half_footprint, 0);
    // Two halves fill one full register: a full value then needs r0.y.
    const VirtualRegister pair[] = {vr(0, 4, RegFile::Half), vr(0, 4, RegFile::Half), vr(1, 4)};
    CHECK(run(a630, pair, 3, out).status == AllocStatus::Ok);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[1], 1);
    CHECK_EQ(out[2], 1);
    // A half value high in the half file: hr47.w is the high half of r23.w; the footprint is 24.
    const VirtualRegister high[] = {vr(0, 1, RegFile::Half, 1, 1, regid(47, 3))};
    const AllocResult rh = run(a630, high, 1, out);
    CHECK(rh.status == AllocStatus::Ok);
    CHECK_EQ(rh.usage.full_footprint, 24);
  }
  {
    // Separate files (A5xx): the half value takes hr0.x; both footprints are 1.
    const ChipInfo a530 = gpu(530);
    const VirtualRegister regs[] = {vr(0, 4), vr(1, 4, RegFile::Half)};
    const AllocResult r = run(a530, regs, 2, out);
    CHECK(r.status == AllocStatus::Ok);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[1], 0);
    CHECK_EQ(r.usage.full_footprint, 1);
    CHECK_EQ(r.usage.half_footprint, 1);
  }
}

void test_shared() {
  uint8_t out[8] = {};
  const VirtualRegister regs[] = {vr(0, 4, RegFile::Shared, 4, 4), vr(0, 4, RegFile::SharedHalf), vr(0, 4)};
  {
    // A6xx: the shared vec4 at r48.x-r48.w covers halves 0-7 of the shared file, so the half shared value lands at half 8, regid 0xc8
    // (the low half of r49.x).
    const ChipInfo a630 = gpu(630);
    const AllocResult r = run(a630, regs, 3, out);
    CHECK(r.status == AllocStatus::Ok);
    CHECK_EQ(out[0], 0xc0);
    CHECK_EQ(out[1], 0xc8);
    CHECK_EQ(out[2], 0);
    CHECK(r.usage.uses_shared);
    CHECK_EQ(r.usage.full_footprint, 1);
    CHECK(verify(a630, regs, 3, out));
  }
  {
    // A5xx: separate half shared file.
    const ChipInfo a530 = gpu(530);
    const AllocResult r = run(a530, regs, 3, out);
    CHECK(r.status == AllocStatus::Ok);
    CHECK_EQ(out[1], 0xc0);
  }
  // A4xx has no shared registers.
  CHECK(run(gpu(420), regs, 3, out).status == AllocStatus::BadRegister);
  // Shared file is 8 vec4: a ninth does not fit.
  VirtualRegister nine[9];
  for (auto& r : nine) r = vr(0, 1, RegFile::Shared, 4, 4);
  uint8_t out9[9] = {};
  const AllocResult r9 = run(gpu(630), nine, 9, out9);
  CHECK(r9.status == AllocStatus::OutOfRegisters && r9.index == 8);
}

void test_limits() {
  const ChipInfo a630 = gpu(630);
  // 48 vec4 live together fill r0-r47 (footprint 48); a 49th does not fit.
  VirtualRegister regs[49];
  uint8_t out[49] = {};
  for (auto& r : regs) r = vr(0, 10, RegFile::Full, 4, 4);
  const AllocResult full = run(a630, regs, 48, out);
  CHECK(full.status == AllocStatus::Ok);
  CHECK_EQ(full.usage.full_footprint, 48);
  CHECK_EQ(out[47], regid(47, 0));
  const AllocResult over = run(a630, regs, 49, out);
  CHECK(over.status == AllocStatus::OutOfRegisters && over.index == 48);
  // Malformed registers.
  const VirtualRegister backwards[] = {vr(5, 4)};
  CHECK(run(a630, backwards, 1, out).status == AllocStatus::BadRegister);
  const VirtualRegister empty[] = {vr(0, 1, RegFile::Full, 0)};
  CHECK(run(a630, empty, 1, out).status == AllocStatus::BadRegister);
  const VirtualRegister wide[] = {vr(0, 1, RegFile::Full, 17)};
  CHECK(run(a630, wide, 1, out).status == AllocStatus::BadRegister);
  const VirtualRegister odd_align[] = {vr(0, 1, RegFile::Full, 1, 3)};
  CHECK(run(a630, odd_align, 1, out).status == AllocStatus::BadRegister);
  // Output view of the wrong size.
  CHECK(allocate_registers(g_alloc, a630, ArrayView<const VirtualRegister>(regs, 2), ArrayView<uint8_t>(out, 1)).status ==
        AllocStatus::BadRegister);
  CHECK(alloc_status_name(AllocStatus::Conflict)[0] != '\0');
}

uint32_t g_seed = 12345;
uint32_t next_random() {
  g_seed = g_seed * 1103515245u + 12345u;
  return g_seed >> 8;
}

void test_random() {
  static constexpr uint32_t kIds[] = {505, 530, 630, 650, 660};
  constexpr uint32_t kCount = 160;
  VirtualRegister regs[kCount];
  uint8_t out[kCount] = {};
  uint32_t placed = 0, refused = 0;
  for (const uint32_t id : kIds) {
    const ChipInfo c = gpu(id);
    for (uint32_t round = 0; round < 60; ++round) {
      for (uint32_t i = 0; i < kCount; ++i) {
        const uint32_t start = next_random() % 200;
        static constexpr RegFile kFiles[] = {RegFile::Full, RegFile::Full, RegFile::Full, RegFile::Half, RegFile::Shared, RegFile::SharedHalf};
        const RegFile file = kFiles[next_random() % 6];
        const bool shared = file == RegFile::Shared || file == RegFile::SharedHalf;
        static constexpr uint8_t kAligns[] = {1, 2, 4};
        const uint8_t align = kAligns[next_random() % 3];
        uint8_t width = static_cast<uint8_t>(1 + next_random() % (shared ? 2 : 4));
        regs[i] = vr(start, start + next_random() % 30, file, width, align);
      }
      // A few fixed registers early in the program, apart from each other.
      regs[0] = vr(0, 40, RegFile::Full, 2, 1, 0);
      regs[1] = vr(10, 60, RegFile::Full, 4, 4, regid(10, 0));
      const AllocResult r = run(c, regs, kCount, out);
      if (r.status == AllocStatus::Ok) {
        ++placed;
        CHECK(verify(c, regs, kCount, out));
      } else {
        ++refused;
        CHECK(r.status == AllocStatus::OutOfRegisters);
      }
    }
  }
  printf("  random programs: %u allocated, %u out of registers\n", placed, refused);
  CHECK(placed > 0);
}

void test_out_of_memory() {
  const ChipInfo a630 = gpu(630);
  VirtualRegister regs[80];
  uint8_t out[80] = {};
  for (uint32_t i = 0; i < 80; ++i) regs[i] = vr(i, i + 5, RegFile::Full, 1, 1, i == 0 ? 0 : kNotFixed);
  bool reached_ok = false;
  for (int64_t limit = 0; limit < 32 && !reached_ok; ++limit) {
    g_alloc.fail_after = limit;
    const AllocResult r = run(a630, regs, 80, out);
    g_alloc.fail_after = -1;
    CHECK(r.status == AllocStatus::Ok || r.status == AllocStatus::OutOfMemory);
    reached_ok = r.status == AllocStatus::Ok;
  }
  CHECK(reached_ok);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_basic();
  test_fixed();
  test_half_full();
  test_shared();
  test_limits();
  test_random();
  test_out_of_memory();
  if (g_alloc.live != 0) {
    printf("FAILED: %lld allocations leaked\n", (long long)g_alloc.live);
    ++g_failed;
  }
  if (g_failed) {
    printf("AdrenoIr3RegAllocTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoIr3RegAllocTest: all passed\n");
  return 0;
}
